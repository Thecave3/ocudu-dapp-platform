# Vendored libe3 E3AP grammar

`e3ap-1.0.0.asn1` is the E3AP grammar of the Northeastern University
[libe3](https://github.com/wineslab/libe3) project, copied verbatim from
`messages/asn1/V1/e3ap-1.0.0.asn1` of libe3 **0.6.0** at commit
`2d337a4ab2f0dc4e0518e003e62019d7953bd48c` (upstream branch
`fix/109-asn1c-runtime`), the commit `third_party/libe3` selects. Apache-2.0
(see the file header). Do not edit it; re-vendor it.

It is libe3's grammar **as it is upstream today**, kept as the reference the
shared grammar is checked against. OCUDU's codecs are not generated from it:
they are generated from `schemas/e3/e3ap-shared-1.0.0.asn1`, which is this
grammar with further additions appended behind each extension marker, after
libe3's own, and which is proposed to libe3 as its next `e3ap-1.0.0.asn1`
(`tests/interop/libe3/patches/0001`; see
[docs/dapp/e3_alignment.md](../../../../docs/dapp/e3_alignment.md)).

- `python/tests/test_libe3_interop.py` (`dapp_e3ap_libe3.interop`) requires
  every type here to have the identical root in the shared grammar, libe3's own
  additions to come first, and the additions that follow to be exactly the
  pinned list; and `ocudu_e3`'s codec to reproduce libe3's own encoder vectors
  byte for byte.
- `ocudu_e3.libe3` compiles it as a libe3 decoder for the Python tests.

`e3ap-1.0.0.proto` is libe3's Protobuf schema, likewise vendored verbatim;
`schemas/e3/protobuf/e3ap-shared-1.0.0.proto` is its wire superset (libe3's
fields unchanged, the shared additions numbered from 100).

Configure-time checks compare both vendored files to the `third_party/libe3`
checkout, so a submodule bump that changes either fails the configure step
until the copy is re-vendored.

The end-to-end tests under `tests/interop/libe3` build that 0.6.0 library
twice, unmodified and with the proposed series, and run its dApp role against
the OCUDU agent. See the
[interop report guide](../../../../tests/interop/libe3/README.md) for the
variants, the transports and the itemized libe3 #84 comparison.
