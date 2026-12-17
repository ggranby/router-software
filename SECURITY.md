# Security Policy

## Supported versions

Only the latest release (and `main`) receives fixes. Hornet Link is pre-1.0;
older tags are not patched.

## Reporting a vulnerability

Please **do not** open a public issue for security problems. Use GitHub's
private vulnerability reporting instead:

1. Go to the repository's **Security** tab.
2. Choose **Report a vulnerability** and describe the issue, affected version,
   and steps to reproduce.

You should receive an acknowledgement within 7 days. Please allow time for a
fix to be released before disclosing publicly.

## Scope and threat model

Hornet Link runs on a local gaming PC. Its inputs are treated as untrusted and
are bounds-checked and fuzzed in CI:

| Input | Source | Exposure |
|---|---|---|
| Hornet-native exporter state | UDP `127.0.0.1:42003` | Loopback only. Datagrams without the `HLN 2` header are dropped; unknown ids and malformed lines are skipped. |
| Protocol v2 frames | USB/serial devices | Any connected device. Frames are length-limited, COBS-framed and CRC-checked. |

Inputs from devices are checked against the control catalogue (known id,
allowed action, value in range) before they are sent to the exporter on
`127.0.0.1:42004`; anything else gets a NACK. Any connected device can still
operate cockpit controls; this is by design.

Release binaries are not code-signed yet. Verify downloads against the
`SHA256SUMS.txt` published with each release.
