# InfinOS Task IPC Protocol

## 1. Purpose

This document specifies the versioned task request/response protocol shared
between InfinOS Control and Worker protection domains.

The transport is Microkit protected procedure calls (PPCs), using seL4
message registers.

## 2. Transport limits

| Property | Value |
|---|---:|
| Target architecture | AArch64 |
| seL4 message-register capacity | 120 words |
| AArch64 message-register width | 8 bytes |
| InfinOS application limit | 16 words |
| InfinOS application limit in bytes | 128 bytes |

The 16-word limit is an InfinOS policy limit, not the seL4 transport limit.

## 3. Protocol constants

Defined in `task_protocol.h`:

| Constant | Value | Meaning |
|---|---:|---|
| `INFINOS_PROTOCOL_VERSION` | 1 | Current protocol version |
| `INFINOS_MSG_TASK` | 1 | Task request message label |
| `INFINOS_MSG_WORDS` | 3 | Required request length |
| `INFINOS_TASK_ECHO` | 1 | Supported echo task |
| `INFINOS_STATUS_OK` | 0 | Request accepted |
| `INFINOS_STATUS_DENIED` | 1 | Task not authorized/supported |
| `INFINOS_STATUS_INVALID` | 2 | Invalid request |
| `INFINOS_STATUS_UNSUPPORTED_VERSION` | 3 | Unsupported protocol version |

## 4. Request layout

The logical request is `infinos_task_request_t`:

| Message register | Field | Type | Current valid value |
|---|---|---|---:|
| MR0 | `version` | `uint32_t` | 1 |
| MR1 | `task_id` | `uint32_t` | 1 |
| MR2 | `payload` | `uint32_t` | 42 |

The request message label is `INFINOS_MSG_TASK` (1), and its message
length must be exactly three words.

The C structure describes logical fields. It is not copied directly into
IPC memory; each field is transferred through its corresponding message
register.

## 5. Response layout

The logical response is `infinos_task_response_t`.

| Message register | Field | Type |
|---|---|---|
| MR0 | `status` | `infinos_status_t` (`uint32_t`) |

The response label is zero and its length is exactly one word.

## 6. Validation order

Worker must validate message metadata before reading request registers.

1. Verify the request label.
2. Verify the exact request word count.
3. Enforce the InfinOS application word limit.
4. Read the request fields.
5. Validate protocol version.
6. Validate task identifier.
7. Validate task payload.

Invalid metadata must not cause Worker to read missing request registers.

## 7. Status behavior

| Condition | Response |
|---|---|
| Valid version, task and payload | `INFINOS_STATUS_OK` |
| Unsupported task identifier | `INFINOS_STATUS_DENIED` |
| Invalid label, length or payload | `INFINOS_STATUS_INVALID` |
| Unsupported protocol version | `INFINOS_STATUS_UNSUPPORTED_VERSION` |

## 8. Security and compatibility rules

- Control is the caller of the Worker PPC endpoint.
- Worker validates every request independently.
- A caller must not assume that a request is valid because it originated
  from Control.
- Protocol changes must increment the protocol version when compatibility
  cannot be preserved.
- The application limit must remain no greater than the target transport
  capacity.
- Request and response structure sizes are checked at compile time.

## 9. Verification

The protocol is covered by:

- Host-side unit tests in `tests/unit/test_task_validation.c`.
- Capability-isolation checks in `tests/security/test_capability_isolation.py`.
- AArch64 Microkit compilation and loader generation.
- QEMU runtime protected-call tests covering:
  - Valid request.
  - Invalid message label.
  - Short message.
  - Oversized application message.
  - Unsupported protocol version.
  - Unsupported task.
  - Invalid payload.
- WASM regression test confirming guest execution still returns 42.

All seven runtime IPC cases passed on the QEMU AArch64 target on
2026-11-08.
