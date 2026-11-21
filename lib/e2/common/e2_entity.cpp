// SPDX-FileCopyrightText: Copyright (C) 2021-2026 Software Radio Systems Limited
// SPDX-FileCopyrightText: Copyright (C) 2026 OCUDU contributors
// SPDX-License-Identifier: BSD-3-Clause-Open-MPI
// Portions of this file may implement 3GPP specifications, which may be subject to additional licensing requirements.

#include "e2_entity.h"
#include "../procedures/ric_connection_loss_routine.h"
#include "../procedures/ric_connection_removal_routine.h"
#include "../procedures/ric_connection_setup_routine.h"
#include "../procedures/ric_reconnection_routine.h"
#include "e2_impl.h"
#include "e2_subscription_manager_impl.h"
#include "ocudu/e2/e2.h"
#include "ocudu/support/synchronization/sync_event.h"
#include <algorithm>
#include <thread>

using namespace ocudu;
using namespace asn1::e2ap;

e2_entity::e2_entity(const e2ap_config& cfg_, e2_agent_dependencies dependencies) :
  logger(dependencies.logger),
  cfg(cfg_),
  task_exec(dependencies.task_exec),
  timers(dependencies.timers),
  main_ctrl_loop(128),
  node_cfg_timeout(timers.create_timer()),
  node_component_config_provider(std::move(dependencies.node_component_config_provider))
{
  e2sm_mngr         = std::make_unique<e2sm_manager>(logger);
  subscription_mngr = std::make_unique<e2_subscription_manager_impl>(*e2sm_mngr);

  for (auto& e2sm_module : dependencies.e2sm_modules) {
    auto [ran_func_id, oid, packer, interface] = std::move(e2sm_module);
    e2sm_handlers.push_back(std::move(packer));
    interface->set_ran_function_update_notifier(this);
    e2sm_mngr->add_e2sm_service(oid, std::move(interface));
    subscription_mngr->add_ran_function_oid(ran_func_id, oid);
    node_ran_functions.emplace_back(ran_func_id, oid);
  }

  e2ap = std::make_unique<e2_impl>(e2_impl_dependencies{.logger            = logger,
                                                        .agent_notifier    = *this,
                                                        .timers            = dependencies.timers,
                                                        .e2_client         = dependencies.e2_client,
                                                        .subscription_mngr = *subscription_mngr,
                                                        .e2sm_mngr         = *e2sm_mngr,
                                                        .task_exec         = dependencies.task_exec});

  node_component_config_provider->set_update_handler([this](e2_node_component_config node_cfg, bool is_update) {
    on_node_component_config_change(std::move(node_cfg), is_update);
  });
}

void e2_entity::on_node_component_config_change(e2_node_component_config node_cfg, bool is_update)
{
  // The RIC learns the configuration in force from the E2 Setup of the next connection.
  if (stopped or not ric_connected) {
    return;
  }
  e2_node_configuration_update_message request;
  if (is_update) {
    request.updates.push_back(std::move(node_cfg));
  } else {
    request.additions.push_back(std::move(node_cfg));
  }
  if (not main_ctrl_loop.schedule([this, request = std::move(request)](coro_context<async_task<void>>& ctx) mutable {
        CORO_BEGIN(ctx);
        if (stopped or not ric_connected) {
          CORO_EARLY_RETURN();
        }
        CORO_AWAIT(e2ap->handle_e2_node_configuration_update(request));
        CORO_RETURN();
      })) {
    logger.error("Failed to schedule an E2 Node Configuration Update");
  }
}

void e2_entity::start()
{
  // Start a 5-second timeout so that the setup coroutine is not blocked indefinitely waiting for
  // interface-setup bytes that may never arrive (e.g. if no F1/NG/E1 setup is performed).
  // Dispatch the callback body to task_exec so the aggregator event is only accessed on the E2 thread.
  node_cfg_timeout.set(std::chrono::milliseconds(5000), [this]() {
    if (!task_exec.execute([this]() { node_component_config_provider->on_timeout(); })) {
      logger.warning("Failed to dispatch node config timeout to E2 executor");
    }
  });
  node_cfg_timeout.run();

  if (not task_exec.execute([this]() {
        main_ctrl_loop.schedule([this](coro_context<async_task<void>>& ctx) {
          CORO_BEGIN(ctx);
          CORO_AWAIT(launch_async<ric_connection_setup_routine>(
              cfg, *node_component_config_provider, *e2sm_mngr, *e2ap, timers, logger, stopped, ric_connected));
          CORO_RETURN();
        });
      })) {
    report_fatal_error("Unable to dispatch E2AP setup procedure");
  }
}

void e2_entity::stop()
{
  sync_event stop_sync;
  auto       tk = stop_sync.get_token();

  stopped = true;

  // Stop E2 interface, so the procedures exits promptly.
  while (not task_exec.execute([this]() { e2ap->stop(); })) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  // Stop and delete RIC connection.
  // Note: tk is copied, not moved, because a failed defer destroys the task and its token copy.
  while (not task_exec.defer([this, tk]() mutable {
    if (not main_ctrl_loop.schedule([this, tk = std::move(tk)](coro_context<async_task<void>>& ctx) {
          CORO_BEGIN(ctx);
          CORO_AWAIT(disconnect_ric());

          // RIC disconnection successfully finished. Stop the main task loop.
          // Dispatch main async task loop destruction via defer so that the current coroutine ends successfully.
          while (not task_exec.defer([tk]() {
            // Releases the token.
          })) {
            logger.warning("Unable to stop E2 Agent. Retrying...");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
          }
          CORO_RETURN();
        })) {
      logger.error("Failed to schedule the RIC disconnection. The E2 TNL association is left up.");
    }
  })) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  // Let only the dispatched tasks keep the token.
  tk.reset();

  stop_sync.wait();
}

void e2_entity::on_e2_disconnection()
{
  if (stopped) {
    return;
  }
  ric_connected = false;
  if (not main_ctrl_loop.schedule([this](coro_context<async_task<void>>& ctx) {
        CORO_BEGIN(ctx);
        CORO_AWAIT(launch_async<ric_connection_loss_routine>(*subscription_mngr, logger));
        reconnect_to_ric();
        CORO_RETURN();
      })) {
    logger.error("Failed to schedule RIC connection loss handling. Stopping subscriptions.");
    subscription_mngr->stop();
  }
}

void e2_entity::on_ran_function_definition_update(const std::string& oid)
{
  // The RIC learns the description in force from the E2 Setup of the next connection.
  if (stopped or not ric_connected) {
    return;
  }
  // An update that has not started carries the description as it is when it starts, which covers this change too.
  if (std::find(scheduled_service_updates.begin(), scheduled_service_updates.end(), oid) !=
      scheduled_service_updates.end()) {
    return;
  }
  scheduled_service_updates.push_back(oid);
  if (not main_ctrl_loop.schedule(
          [this, oid, request = e2_ric_service_update_message{}](coro_context<async_task<void>>& ctx) mutable {
            CORO_BEGIN(ctx);
            scheduled_service_updates.erase(
                std::remove(scheduled_service_updates.begin(), scheduled_service_updates.end(), oid),
                scheduled_service_updates.end());
            if (stopped or not ric_connected) {
              CORO_EARLY_RETURN();
            }
            {
              std::optional<uint16_t> ran_function_id = e2sm_mngr->get_supported_ran_function_id(oid);
              e2sm_interface*         e2sm            = e2sm_mngr->get_e2sm_interface(oid);
              if (not ran_function_id.has_value() or e2sm == nullptr) {
                logger.info("The RIC has not accepted the RAN function with OID {}, no RIC Service Update", oid);
                CORO_EARLY_RETURN();
              }
              e2_ran_function_update update;
              update.ran_function_id = ran_function_id.value();
              update.oid             = oid;
              update.definition      = e2sm->get_e2sm_packer().pack_ran_function_description();
              update.revision        = e2sm->get_e2sm_packer().get_ran_function_revision();
              if (update.definition.empty()) {
                logger.error("Failed to pack the description of the RAN function with OID {}", oid);
                CORO_EARLY_RETURN();
              }
              request.modified.push_back(std::move(update));
            }
            CORO_AWAIT(e2ap->handle_ric_service_update_request(request));
            CORO_RETURN();
          })) {
    scheduled_service_updates.pop_back();
    logger.error("Failed to schedule the RIC Service Update of the RAN function with OID {}", oid);
  }
}

e2_ric_service_update_message e2_entity::make_service_update(const std::vector<e2_ran_function_id_revision>& accepted)
{
  e2_ric_service_update_message request;
  for (const auto& [ran_function_id, oid] : node_ran_functions) {
    e2sm_interface* e2sm = e2sm_mngr->get_e2sm_interface(oid);
    if (e2sm == nullptr) {
      continue;
    }
    e2_ran_function_update function;
    function.ran_function_id = ran_function_id;
    function.oid             = oid;
    function.definition      = e2sm->get_e2sm_packer().pack_ran_function_description();
    function.revision        = e2sm->get_e2sm_packer().get_ran_function_revision();
    if (function.definition.empty()) {
      logger.error("Failed to pack the description of the RAN function with OID {}", oid);
      continue;
    }
    auto known = std::find_if(accepted.begin(), accepted.end(), [id = ran_function_id](const auto& item) {
      return item.ran_function_id == id;
    });
    if (known == accepted.end()) {
      request.added.push_back(std::move(function));
    } else if (known->revision != function.revision) {
      request.modified.push_back(std::move(function));
    }
  }
  for (const e2_ran_function_id_revision& item : accepted) {
    if (std::none_of(node_ran_functions.begin(), node_ran_functions.end(), [&item](const auto& function) {
          return function.first == item.ran_function_id;
        })) {
      request.deleted.push_back(item);
    }
  }
  return request;
}

void e2_entity::on_e2_removal_by_ric()
{
  // The E2 interface stays down until the node restarts: the TNL association goes without a connection loss, so no
  // reconnection follows.
  logger.warning("The Near-RT RIC removed the E2 interface");
  ric_connected = false;
}

void e2_entity::on_ric_service_query(const std::vector<e2_ran_function_id_revision>& accepted)
{
  if (stopped or not ric_connected) {
    return;
  }
  // The answer waits for the RIC Service Updates that are scheduled before it, so that it describes the RAN functions
  // as they are when it is sent.
  if (not main_ctrl_loop.schedule(
          [this, accepted, request = e2_ric_service_update_message{}](coro_context<async_task<void>>& ctx) mutable {
            CORO_BEGIN(ctx);
            if (stopped or not ric_connected) {
              CORO_EARLY_RETURN();
            }
            request = make_service_update(accepted);
            CORO_AWAIT(e2ap->handle_ric_service_update_request(request));
            CORO_RETURN();
          })) {
    logger.error("Failed to schedule the RIC Service Update that answers a RIC Service Query");
  }
}

async_task<void> e2_entity::disconnect_ric()
{
  return launch_async<ric_connection_removal_routine>(
      *e2ap, *subscription_mngr, ric_connected, cfg.e2_removal_on_stop, logger);
}

void e2_entity::reconnect_to_ric()
{
  if (stopped) {
    return;
  }
  if (not main_ctrl_loop.schedule([this, success = false](coro_context<async_task<void>>& ctx) mutable {
        CORO_BEGIN(ctx);
        CORO_AWAIT_VALUE(
            success,
            launch_async<ric_reconnection_routine>(
                cfg, *node_component_config_provider, *e2sm_mngr, *e2ap, timers, logger, stopped, ric_connected));
        if (success) {
          logger.info("RIC reconnection successful.");
        } else {
          logger.info("RIC reconnection failed - E2 Setup rejected.");
        }
        CORO_RETURN();
      })) {
    logger.error("Failed to schedule RIC reconnection.");
  }
}
