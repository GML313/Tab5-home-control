# 实施计划：ESP32 摄像头 → Orin Nano 视觉识别 → TonyBot

Status: **plan only; no implementation yet.**

Context: this plan carries forward the conclusions of
`session-d0d8d52d-e8ae-4dca-8cd7-5249e01a3bc9` into the current
`Tab5-home-control` workspace. The target is a first end-to-end prototype, not a
finished product.

## 1. Goal

Use an ESP32-S3 camera as the video source, detect a person on the Orin Nano,
and control TonyBot according to a small, explicit policy:

- head servos follow the detected person's horizontal position (real-time path);
- presence or a recognized gesture triggers an action group (discrete path);
- the chain fails safe on camera, network, or serial loss.

The first version should prove the complete path before adding gesture
recognition or Tab5 integration.

## 2. Scope and non-goals

In scope:

- MJPEG camera stream ingest with reconnect;
- YOLO11s person detection on the Orin Nano;
- optional tracking to stabilize the selected person and avoid repeated actions;
- USB-TTL serial control of TonyBot using the official `CMD` protocol;
- a policy/state machine with cooldown, one-action-at-a-time, and timeout rules;
- a local CLI, configuration, logs, and probe/test scripts.

Not in scope for the first version:

- modifying the STM32 servo-control board or needing its source;
- parsing `.rob` (ACT-40) files at runtime;
- continuous walking or a new gait;
- native Tab5 UI changes;
- full-screen video playback on Tab5;
- replacing the robot's Wi-Fi/UDP control without an explicit decision.

## 3. Important architecture decision

The previous session proposed a direct **USB-TTL serial** link from the Orin Nano
to TonyBot. The existing Tab5 implementation instead controls the robot with a
custom **UDP** protocol on port 5005 (`P`, `A<number>`), and the robot-side
program for that protocol lives outside this repository. These are two
different robot-side programs, not two equivalent transports for the same
running program.

Therefore, before code is written, choose one command owner:

| Option | Robot-side requirement | Head follow | Cost | Recommendation |
| --- | --- | --- | --- | --- |
| A. Orin Nano → USB-TTL serial | Official MicroPython/Arduino serial-slave program | Yes (`CMD\|2\|angle\|$`) | Low on Jetson and robot; reflash/start slave program | Recommended for the first prototype |
| B. Orin Nano → UDP directly | Existing custom UDP script, extended as needed | No today; needs a robot-side extension | Low Jetson work, robot-script work for head/stop | Acceptable only if UDP must remain the single control path |
| C. Orin Nano → Tab5 → robot | Tab5 firmware bridge and new network protocol | Only if Tab5 gains a head-angle path | Highest; adds a failure point | Defer until the vision loop itself works |

Rules for the chosen option:

- only one component sends motion commands to TonyBot at a time;
- do not assume the Tab5 UDP service and the official serial slave can run at
  the same time;
- the existing `stop = 19` mapping is a queued action-group stop. It is not a
  guaranteed emergency stop; verify the robot-side behavior before relying on
  it for safety.

## 4. Recommended first prototype

```
ESP32-S3 camera
  └─ MJPEG over Wi-Fi ──► Orin Nano
                            ├─ stream intake (frame drop / reconnect)
                            ├─ YOLO11s person detection
                            ├─ optional ByteTrack-style tracking
                            ├─ policy/state machine
                            └─ USB-TTL 9600 8N1
                                   CMD|1|<action>|$
                                   CMD|2|<angle>|$
                                   │
                                   ▼
                         TonyBot ESP32 serial slave
                                   │
                                   ▼
                         servo control board (do not modify)
```

Keep Tab5 out of the control loop for phase 1. It can later be a status/control
surface, but one owner must remain authoritative.

## 5. Interfaces

### 5.1 Camera input

- Configuration: stream URL, optional username/password, expected FPS,
  reconnect delay, maximum frame age.
- Target processing size: start with a downscaled 640 x 480 or 640 x 360 frame,
  even if the camera sends a larger MJPEG stream.
- Frame policy: always process the newest frame; drop stale frames instead of
  building a queue.
- Reconnect on open failure, read timeout, or corrupted frame; log the reason.
- The exact camera model, firmware, and stream URL are still to be confirmed.

### 5.2 Vision result

The detector returns a small internal record, for example:

```text
Detection:
  timestamp
  bbox (x1, y1, x2, y2)
  confidence
  track_id (optional)
  label
```

The policy consumes detections plus the current time. It must not open sockets
or call the robot directly.

### 5.3 Robot serial link

- Settings: port, baud rate 9600, 8N1, command timeout, inter-command delay.
- Wiring from the previous session: USB-TTL TX/RX crossed to TonyBot IO27/IO19,
  with a common ground. Use 3.3 V TTL levels; verify the actual board before
  connecting.
- Commands known from the official protocol:

  | Function | Example | Meaning |
  | --- | --- | --- |
  | 1 | `CMD\|1\|21\|$` | run action group 21 |
  | 2 | `CMD\|2\|90\|$` | head servo to 90 degrees |
  | 3 | `CMD\|3\|$` | read battery voltage |
  | 4 | `CMD\|4\|$` | read ultrasonic distance |
  | 5 | `CMD\|5\|$` | read IMU angle |

- The exact reply format, framing bytes, and whether a command can be sent while
  an action group is running must be verified with a serial monitor before the
  parser is finalized.
- The serial module is the only code allowed to write to the robot port. It
  serializes calls, enforces the inter-command delay, and closes the port on
  shutdown or error.

### 5.4 Policy input and output

Proposed state machine:

- `IDLE`: no target; optionally center the head to 90 degrees once;
- `ENGAGED`: one tracked person; update head angle at about 5 Hz subject to the
  robot's reply/timeout behavior;
- `ACTION`: run one action group; ignore new action requests until the cooldown
  expires;
- `FAULT`: camera/serial failure; stop issuing motion commands and report the
  reason.

Required guards:

- target selection hysteresis and a minimum confidence;
- horizontal dead band so the head does not oscillate;
- action cooldown and de-duplication for the same gesture/action;
- process heartbeat and graceful shutdown;
- optional battery/ultrasonic checks before motion.

## 6. Proposed code layout

Keep the Jetson component independent of the ESP-IDF build. A possible layout
inside this workspace is:

```text
robot_vision/                 # new, not referenced by CMakeLists.txt
  README.md
  pyproject.toml
  config/example.yaml
  src/robot_vision/
    camera.py                 # MJPEG intake, reconnect, frame drop
    detector.py               # YOLO11s wrapper
    tracker.py                # optional persistent track ids
    policy.py                 # state machine and action mapping
    serial_link.py            # CMD protocol, timeout, serialization
    app.py                    # wiring, logging, CLI entry point
  scripts/
    probe_camera.py
    probe_robot.py
  tests/
    test_serial_frames.py
    test_policy.py
    test_reconnect.py
```

These are proposed boundaries; no files exist yet. If the project should live
in a separate repository, this layout can be moved without changing the
protocol boundaries.

## 7. Milestones

### M0. Confirm facts (about half a day)

Deliverable: a short verification note.

- confirm the camera model, firmware, stream URL, and usable resolution/fps;
- confirm which program is running on TonyBot and whether the serial slave can
  be started without losing the Tab5 UDP function;
- verify serial wiring, 9600 8N1 framing, replies, action 9/10/21, head angle
  90, and stop action behavior;
- confirm the action-group IDs to be used for the demo;
- record whether the Orin Nano is directly available and its Python/PyTorch/
  TensorRT environment.

### M1. Camera and detection loop (1–2 days)

Deliverable: a Jetson script that opens the stream, runs YOLO11s person
detection, overlays results, and logs measured FPS and frame age.

Acceptance: 10 minutes of continuous operation; stale frames are dropped;
camera disconnect/reconnect is reported; no serial traffic yet.

### M2. Serial link and robot probe (about 1 day)

Deliverable: a serial module CLI that can run confirmed action groups and set
head angles, with a mock-based unit test.

Acceptance: repeatable command timing and timeouts; no concurrent writes; the
probe tool can safely test the robot independently of vision.

### M3. Vision-to-action policy (1–2 days)

Deliverable: the state machine plus a minimal mapping.

Suggested MVP mapping:

- no person for a short grace period → no new actions;
- one person present for 2 seconds → one greeting/wave action (id 9);
- head follows the person's horizontal position while the person is stable;
- action groups have a cooldown and never overlap.

Acceptance: the action fires once rather than on every frame; losing the stream
stops new action requests; measured end-to-end latency is recorded.

### M4. Stability and safety (about 1 day)

Deliverable: logs, reconnect handling, config validation, and a test matrix.

Acceptance: 30 minutes of continuous operation; simulated camera loss, serial
loss, and process restart do not produce a command flood; exit returns the
process cleanly.

### M5. Later, only after M4 (separate decision)

- choose a gesture/pose model if "body action recognition" means more than
  presence and head follow;
- decide whether Tab5 is a display/control surface;
- if Tab5 must control the robot, define a single owner and a network protocol;
- only then add MCP tools or UI changes.

## 8. Verification matrix

- serial framing: every supported command type, good and malformed replies;
- mock serial: timeout, no response, port close, concurrent request rejection;
- camera: startup, timeout, corrupted frame, reconnect, URL failure;
- detector: zero/one/multiple people, confidence threshold, stable target choice;
- policy: cooldown, action in progress, missing target, stream loss, shutdown;
- integration: person enters/leaves frame, head angle updates, action fires once;
- safety: unplug serial, cut Wi-Fi, kill process, stop action, low battery if
  available.

## 9. Risks and known limits

- The exact camera and robot firmware are not yet confirmed; M0 must happen
  before implementation.
- Head movement can be updated frequently, but walking remains action-group
  based. "Real-time" applies to the head/servo path, not continuous gait.
- The official serial protocol and the existing UDP protocol belong to different
  robot-side programs. Running both requires a robot-side integration decision.
- The robot protocol has no authentication. Keep camera, Jetson, and robot on a
  trusted local network.
- The current Tab5 `stop` is queued behind a running action. A guaranteed
  preemptive stop would require robot-side changes.
- YOLO11s performance and serial response timing must be measured on real
  hardware; they are not assumed here.

## 10. Open questions

1. Which camera will be used, and what stream protocol/URL does it expose?
2. Is TonyBot currently running the official serial-slave program, the custom
   UDP program used by Tab5, or another firmware?
3. Does "人体动作识别" mean presence/follow, or gesture/pose recognition that
   triggers specific action groups?
4. Is Tab5 required in this new chain, or is this a Jetson-to-robot project for
   now?
5. Which action IDs are approved for the demo (9, 10, 21, 23, 24, 19, and so on)?
6. What safety behavior is required if the link is lost while an action group is
   executing?
7. Is the Orin Nano reachable from this workspace for development, or should the
   first code be written and tested locally with mocks?
