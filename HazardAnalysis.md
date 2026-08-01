# Hazard Analysis

This is a classroom hazard analysis. It does not claim ISO 14971 or IEC 62304 compliance.

| ID | Failure condition | Cause | Effect | Design control | Verification |
|---|---|---|---|---|---|
| HZ-01 | Patient sensor disconnect | Loose lead or failed input | Invalid data could be treated as valid | Lead-status check, alarm, degraded mode | GPIO 18 fault test |
| HZ-02 | Sensor data timeout | Producer stalls or interface fails | Monitoring uses stale data | 50 ms queue receive timeout | Timeout fault test |
| HZ-03 | Queue overflow | Consumer cannot keep up | Samples are lost | Depth 8, drop-oldest policy, visible drop counter | Stress run |
| HZ-04 | Excessive ISR work | Logging or long processing in ISR | Other urgent work is delayed | Minimal top half and task-based bottom half | Source review and latency test |
| HZ-05 | Inconsistent device state | Concurrent multi-field read/write | Display or alarm sees a mixed snapshot | Priority-inheritance mutex | Source inspection |
| HZ-06 | False recovery | One temporary good sample | Alarm clears too early | Five consecutive valid samples | Recovery trace |
| HZ-07 | Network interference | HTTP processing competes with safety work | Sensor or alarm task is delayed | HTTP server pinned to Core 0 | Core assignment review |
| HZ-08 | Silent task failure | Stack exhaustion or unexpected exit | Safety function stops without notice | Heartbeat counters and startup creation checks | Long-duration run |

## Conceptual Standard Mapping

| Engineering practice | Related industry idea |
|---|---|
| Hazard identification and control | ISO 14971-style risk-management thinking |
| Defined software tasks and interfaces | IEC 62304-style lifecycle and architecture thinking |
| Fault injection and recovery | Robustness and verification testing |
| Timing and heartbeat evidence | Objective verification evidence |
| Repository and build flags | Configuration management |
| Educational-use notice | Clear intended-use limitation |

The project is not clinically validated, certified, or approved for patient use.
