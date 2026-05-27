# IntelliKeep Presentation Speaker Notes

These notes are aligned to the current presentation deck in this folder. They are written to sound natural during a defense rather than like something to read word-for-word. The goal is to give Tanner a reliable speaking path for each slide while still leaving room to adapt in the moment.

---

## Slide 1 — Title
**What to say:**

Hello, and thank you for being here. My name is Tanner Nelson, and today I’ll be presenting IntelliKeep, which is my master’s project.

IntelliKeep is a Bluetooth Low Energy presence detection system for asset management. The project combines custom hardware, embedded firmware, a cloud backend, and user-facing mobile and web interfaces.

The goal was not to build an isolated BLE demo, but a complete end-to-end system that could realistically support monitoring valuable assets in a property or facility.

---

## Slide 2 — Problem and Motivation
**What to say:**

The motivation for IntelliKeep came from a practical problem. Property owners and operators need a reliable way to know whether important items are still present where they should be.

Existing solutions tend to fall into two categories. Consumer trackers are easy to use, but they are usually tied to a closed ecosystem and are not designed for fixed-property monitoring. Enterprise systems can be much more capable, but they also tend to be more expensive and more complex to deploy.

So IntelliKeep was intended to target the middle ground: a lower-cost custom system with real hardware, cloud visibility, and actionable alerts.

---

## Slide 3 — Proposal Requirements Driving the Design
**What to say:**

This slide summarizes the major requirements that drove the design.

At a high level, the system needed to detect whether tagged assets were present within base-station range. It also needed to support NFC-assisted enrollment, tamper reporting, Wi-Fi forwarding, cloud and mobile alerts, and user visibility through both mobile and web interfaces.

There were also technical performance questions, including BLE range, battery life, and collision behavior when several tags are active.

So throughout the presentation, I’ll tie the implementation back to these requirements and show what was fully satisfied, what was reasonably supported, and what still needs more refinement.

---

## Slide 4 — System Architecture
**What to say:**

This slide shows the overall system architecture.

At the bottom are the BLE tags. They periodically advertise compact telemetry containing information such as identity, battery state, tamper status, and wake reason. That information is received by an always-on base station.

The base station acts as the local gateway. It continuously scans for BLE traffic, maintains tag state, publishes local MQTT telemetry, and uploads observations to the cloud over HTTPS.

On the cloud side, the server stores data, manages users and tags, and supports alerts and synchronization. Mobile and web clients then provide the user-facing setup, monitoring, and administrative workflows.

One important design point is that the system supports both local and cloud-connected use. MQTT gives local usefulness, while the cloud provides persistence, user awareness, and notifications.

---

## Slide 5 — Final Operating Model
**What to say:**

This slide summarizes the final operating model that the project converged on.

On the tag side, the behavior is intentionally simple. The tag wakes either on a timer or on an event such as tamper or NFC-related activity. It samples the relevant state, builds a compact BLE advertisement, transmits that advertisement, and then returns to deep sleep.

On the base-station and server side, the system continuously scans for those beacons, updates last-seen and RSSI information, publishes observations, and derives higher-level conditions such as out-of-range or missing states.

This final direction is important because it is simpler and more power-efficient than the earlier connection-oriented idea. The tag does not need to remain awake waiting for a BLE acknowledgment during steady-state use.

---

## Slide 6 — Tag Hardware: Real Prototype
**What to say:**

This slide shows the actual tag hardware.

The tag is built around the ESP32-C3-MINI-1U-N4 BLE module. Around that, the design includes a TPS610994YFFR boost stage, an NT3H2111 NFC quick-add path, a photodiode and comparator tamper circuit, and a switched battery measurement path.

A major challenge here was fitting all of those functions into a very small form factor while still supporting low-power operation.

This is one of the reasons the project became much more than just a software exercise. The tag required real schematic design, PCB layout, component selection, analog debugging, and RF-aware design tradeoffs.

---

## Slide 7 — Base Station Hardware: Real Prototype
**What to say:**

This slide shows the base-station PCB.

The base station serves a very different role from the tag. Instead of being battery powered and asleep most of the time, it is always on. Its job is to scan continuously for BLE traffic, maintain Wi-Fi connectivity, host local services, and bridge information to both the cloud and local MQTT.

The hardware is built around the ESP32-S3-WROOM-1U-N16. It also includes USB-C power input, a CH343P serial bridge for programming and recovery, and a buck converter for the main power rail.

Architecturally, the base station is the system gateway that ties the tags, server, and user-facing software together.

---

## Slide 8 — Mechanical Packaging and Deployability
**What to say:**

In addition to the electronics, I also designed the enclosures for the prototypes.

Both enclosures were designed in Autodesk Fusion and then 3D printed. The tag and base station use cylindrical snap-fit style housings. The tag enclosure includes a photodiode window, and the base-station enclosure includes PCB mounting features, USB-C access, and accommodation for the antenna.

I included this because the project was not just about getting a PCB to work on the bench. It was about moving toward something deployable, where packaging, sensor exposure, connector access, and antenna placement all matter.

---

## Slide 9 — Critical Tag Circuit Blocks
**What to say:**

This slide highlights two critical tag circuits: the regulator path and the tamper circuit.

The regulator path ended up being one of the hardest technical parts of the project. The problem was not only average current consumption. The real difficulty was surviving the transient current demand when BLE starts up, especially from a coin-cell source with meaningful internal resistance.

The tamper path uses a photodiode and nanopower comparator to detect enclosure opening or unexpected light exposure.

These two circuits matter because they show that the most difficult engineering work was often at the hardware and mixed-signal boundary, not just in firmware logic.

---

## Slide 10 — Firmware and Software Stack
**What to say:**

This project also included a broad software stack.

At the lowest level, the tag firmware handles wake classification, state sampling, advertisement generation, and return to sleep. The base-station firmware handles provisioning, BLE scanning, whitelist state management, MQTT, HTTPS server communication, and local status services.

Above that, the Flask backend provides APIs, persistence, user accounts, alert logic, and browser workflows. Then the Android and iOS applications provide onboarding, monitoring, and notification workflows.

So the software side is not just an accessory to the hardware. It is a major part of what makes IntelliKeep usable as a system instead of just a board-level prototype.

---

## Slide 11 — User Interfaces and System Visibility
**What to say:**

This slide shows examples of the mobile and web interfaces.

On the mobile side, the app supports authentication, provisioning, tag views, and notifications. On the web side, the dashboard provides broader administrative visibility and management.

I included these screenshots because they help demonstrate that the project does not stop at sensing or transport. The information is surfaced in a way a user can actually interact with, and the setup and monitoring workflows were part of the engineering scope.

For a system like this, usability matters. A technically correct system that is hard to configure or difficult to interpret would be much less useful in practice.

---

## Slide 12 — Measured Electrical and Communication Results
**What to say:**

This slide summarizes several measured results.

The tag achieved an average deep-sleep current of about 1.5 microamps in the tested low-power condition. During active behavior, the current rises dramatically into roughly the 43 to 47 milliamp range because BLE startup and transmission are much more demanding.

In open-area testing, communication between the tag and base station was reliable out to about 200 meters.

The slide also summarizes the NFC characterization result: about 0.576 microhenries of loop inductance with the assembled resonance tuned near 13.56 megahertz.

Together, these measurements helped identify which parts of the system were already strong and which parts still needed more refinement.

---

## Slide 13 — NFC Characterization and Tuning
**What to say:**

This slide focuses specifically on the NFC quick-add path.

The NT3H2111-based NFC circuit was designed to support simple enrollment, but in practice this required real RF tuning work. The five-turn PCB loop had to be measured and tuned with added capacitance so the assembled circuit would land near the intended 13.56 megahertz operating point.

That matters because NFC performance depends on the real assembled structure, not just the schematic. Loop geometry, IC capacitance, and board parasitics all affect the final behavior.

So this slide helps show that the NFC portion of the project was not a plug-and-play feature. It required actual characterization and tuning.

---

## Slide 14 — NFC Magnetic Pattern Evaluation
**What to say:**

This slide extends the NFC discussion by showing the magnetic coupling pattern evaluation.

A vector network analyzer and a stepper-motor setup were used to measure coupling as a function of orientation. That helped explain why phone reads were sensitive to angle and positioning.

This is useful because it moves beyond simply saying whether NFC worked. It shows that I investigated how it behaved physically and why certain orientations were stronger or weaker.

That characterization informed both the final tuning decisions and realistic expectations for onboarding behavior.

---

## Slide 15 — Main Engineering Challenges and Lessons
**What to say:**

Several of the most important engineering lessons came from debugging and refinement.

The hardest issue overall was coin-cell power delivery during BLE bring-up. The tag could look fine in terms of average power budget and still fail because of transient current demand, battery internal resistance, and regulator behavior.

NFC performance also required more empirical tuning than first-pass calculations alone would suggest. The tamper path likewise required real hardware threshold tuning.

A broader lesson from the project is that low-power embedded systems often succeed or fail at the boundaries between hardware, firmware, and real-world operating conditions rather than in any one domain alone.

---

## Slide 16 — Validation Against Requirements
**What to say:**

This slide connects the implementation back to the original requirements.

Most of the major requirements were satisfied. That includes presence detection, NFC-based enrollment, tamper alert support, cloud and mobile notifications, user visibility, and BLE range.

Multi-base centralized monitoring is architecturally supported, although broader deployment validation is still future work. Collision behavior for a small number of tags is reasonably supported through the analytical model and grace-window logic.

The main requirement that remains only partially satisfied is long-duration battery life on a standard CR2032 cell, because the power path still needs more refinement and validation under realistic pulse loading.

So overall, the project met most of its major requirements, with the main remaining risk concentrated in battery and power-delivery behavior.

---

## Slide 17 — What This Project Demonstrates
**What to say:**

This slide summarizes what I believe the project demonstrates as a master’s-level engineering effort.

It demonstrates custom hardware design, embedded firmware, full-stack integration, practical debugging, and engineering tradeoff judgment.

The project required work across hardware, firmware, backend services, mobile interfaces, and deployment-oriented design decisions such as packaging and onboarding.

So in my view, IntelliKeep is successful not just because isolated parts work, but because the system as a whole works and because the difficult limitations were identified and treated honestly.

---

## Slide 18 — Path Forward
**What to say:**

There are several realistic next steps for IntelliKeep.

One is to continue refinement and move toward pilot deployment support, including completion of Wildcat Microfund processing. Another is to pursue FCC certification and continue the trademark and patent process around the product.

There is also a strong opportunity to integrate more directly with rental property management workflows, since that is one of the clearest application areas for the system.

Finally, a future hardware direction would be a more rugged or weatherproof version of the platform, along with continued improvement of the power path.

So the path forward is not about inventing a completely different system. It is about maturing this prototype into a more deployment-ready product.

---

## Slide 19 — Thank You / Questions
**What to say:**

Thank you for your time. I’m happy to answer any questions.

---

# Optional Q&A Prep

## If asked: Why not just use AirTags or existing consumer trackers?
A good answer is that consumer trackers are optimized for ecosystem convenience, not for a custom property-monitoring system with local gateways, cloud control, and open integration paths. IntelliKeep was intended to occupy a different design space.

## If asked: What is the biggest remaining technical issue?
The clearest answer is the CR2032 power-path problem under BLE pulse loading. That is the main remaining hardware risk and the main reason battery-life validation is only partial.

## If asked: What is the most important engineering lesson?
A strong answer is that average current is not enough. In low-power BLE hardware, transient behavior, source impedance, and regulator response can dominate system success.

## If asked: Why was the beacon-oriented model better?
It simplified the protocol, reduced wake time, and removed unnecessary connection-oriented complexity from the tag side.

## If asked: Why spend so much time on NFC tuning?
Because NFC success depended on the real assembled RF structure, not just nominal component values. Tuning and measurement were necessary to get reliable enrollment behavior.

## If asked: What makes this a master’s-level project?
A strong answer is that the work spans system architecture, custom electronics, embedded firmware, backend services, user interfaces, measured evaluation, and iterative engineering refinement rather than a narrow single-domain prototype.
