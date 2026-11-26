# Reference values

The unit tests compare their results with these files. They were generated from the
prototype (a C firmware and Python tools, since removed from the repository) and record
what it did; where v2 behaves differently on purpose, the tests state the expected v2
result and the reason. The files are no longer regenerated: a deliberate change edits
the affected lines, with the reason in the commit message.

| File | Content |
|---|---|
| `reference_c.txt` | MIF bytes, frame reader fields, phase estimate, send windows, data header, mDNS query match and reply |
| `reference_py.txt` | COBS encoding, CRC-16/CCITT-FALSE |
| `inputs/gauge_ps.txt` | sync observations of real Apple devices, see `inputs/README.md` |

Line format: a kind (`MIF`, `PARSE`, `GAUGE`, `WINDOW`, `DATAHDR`, `MDNS_ASK`,
`MDNS_REPLY`, `MDNS_REPLY_SMALL`, `COBS`, `CRC`), then `key=value` pairs. Byte strings
are lower-case hex, `-` when empty.

Prototype behaviour recorded here that v2 changes on purpose:

- `MDNS_ASK`: the prototype answers every query that contains `_airdrop` or its
  instance name. v2 answers only questions about us and stays silent when our answer
  is already known (RFC 6762 section 7.1); see `tests/unit/test_mdns.cpp` for the
  verdict of each captured query.

Prototype behaviour recorded here that v2 keeps:

- `PARSE`: frames cut short or with a wrong TLV length are still accepted (`ok=1`) with
  only the fields read before the damage.
