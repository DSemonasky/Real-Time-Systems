# Task Table and Timing Evidence

The values in the final column must come from the final representative Wokwi run.

| Component | Period / Trigger | Priority | Core | Communication | Purpose | Measured Evidence |
|---|---:|---:|---:|---|---|---|
| `service_test_isr` | GPIO 18 falling edge | ISR | Hardware | Direct notification | Timestamp event, pulse GPIO 19, wake bottom half | Logic-analyzer pulse |
| `safety_input_task` | Notification-driven | 16 | 1 | Direct task notification | Measure ISR-to-task latency and inject the fault | `___ µs` latency |
| `sensor_acquisition_task` | 10 ms | 15 | 1 | Queue producer | Generate a patient sample | `___ µs` max observed |
| `alarm_response_task` | 50 ms | 14 | 1 | Event group + mutex | Announce alarm and state transitions | `___ µs` max observed |
| `safety_analysis_task` | Queue-driven, 50 ms timeout | 12 | 1 | Queue consumer + event group | Detect hazards and confirm recovery | `___ µs` max observed |
| `verification_monitor_task` | 2 s | 3 | 1 | Mutex snapshot | Print WCET, heartbeats, queue, and drops | Heartbeat sequence |
| `web_monitor_task` | Client/network driven | 4 | 0 | Mutex snapshot | Display noncritical status | Core-0 isolation |

## Evidence to Capture

1. One normal `VERIFY` line.
2. One `SELF-TEST` or `DEGRADED` line.
3. The service-test ISR-to-task latency.
4. A later `VERIFY` line proving heartbeat growth.
5. The maximum observed sensor, analysis, and alarm task times.
6. The dropped-sample count.
7. A GPIO 19 timing screenshot or VCD excerpt.

## Verification Format

```text
VERIFY mode=NORMAL HR=73 lead=OK alarm=OFF q=0/8 bits=0x03
WCET[sen=___ ana=___ alarm=___]us HB[___,___,___,___] dropped=0
```

These are measured maxima from the Wokwi run, not certified worst-case bounds.
