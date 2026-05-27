# IntelliKeep Presentation Full Script

This version is written as a true word-for-word presentation script. It is meant to be something Tanner can actually read from or rehearse directly, especially in the harder technical sections.

---

## Slide 1 — Title

Hello, and thank you for being here.

My name is Tanner Nelson, and today I’ll be presenting IntelliKeep, which is my master’s project.

IntelliKeep is a Bluetooth Low Energy presence detection system for asset management. The project combines custom hardware, embedded firmware, cloud services, and user-facing mobile and web interfaces into one complete system.

The goal of this project was not just to build a small BLE demo or a disconnected prototype. The goal was to design and implement an end-to-end system that could realistically be used to monitor whether important assets are still present where they are supposed to be.

---

## Slide 2 — Problem and Motivation

The motivation for IntelliKeep came from a practical asset-monitoring problem.

Property owners and operators often need to know whether important items are still present where they should be. That could include appliances, electronics, tools, or other valuable equipment distributed across a property or a set of properties.

Existing solutions tend to fall into two categories.

On one side, there are consumer trackers. Those are convenient, but they are usually tied to a specific ecosystem and are not really designed for custom fixed-property monitoring.

On the other side, there are more industrial or enterprise systems. Those can be powerful, but they are often more expensive and more complex to deploy.

So IntelliKeep was intended to target the middle ground: a lower-cost custom system that still provides real hardware, real alerts, and real visibility into asset presence.

---

## Slide 3 — Proposal Requirements Driving the Design

This slide summarizes the major requirements that drove the design.

At a high level, the system needed to detect whether tagged assets were present within range of a base station.

It also needed to support NFC-assisted enrollment, tamper reporting, Wi-Fi forwarding, cloud logging, mobile and web visibility, and user notifications.

In addition to those functional requirements, the project also needed to address technical performance questions such as BLE range, battery life, and collision behavior when several tags are active.

So throughout the rest of the presentation, I’ll connect the implementation back to these requirements and show where the project met them well, where it met them partially, and where future work is still appropriate.

---

## Slide 4 — System Architecture

This slide shows the system architecture at a high level.

At the lowest level are the BLE tags. These periodically advertise compact telemetry that includes information such as identity, battery state, tamper state, and wake reason.

That telemetry is received by a fixed base station, which acts as the always-on local gateway in the system.

The base station continuously scans for BLE traffic, maintains tag state, publishes local MQTT telemetry, and uploads observations to the cloud over HTTPS.

On the cloud side, the server stores data, manages users and tags, and supports synchronization and alert behavior.

Then on top of that, the mobile and web applications provide the user-facing workflows for onboarding, monitoring, and administration.

One important architectural point is that IntelliKeep supports both local and cloud-connected use. MQTT provides local usefulness, while the cloud path provides persistence, account awareness, and notifications.

---

## Slide 5 — Final Operating Model

This slide summarizes the final operating model used in the project.

On the tag side, the behavior is intentionally simple.

The tag wakes either on a timer or on an event such as tamper or NFC-related activity. It samples the relevant state, builds a compact BLE advertisement, transmits that advertisement, and then returns to deep sleep.

On the base-station and server side, the system continuously scans for those beacons, refreshes last-seen and RSSI information, publishes observations, and derives higher-level conclusions such as out-of-range or missing conditions.

This final direction is important because it is simpler and more power-efficient than the earlier connection-oriented idea.

In steady-state operation, the tag does not need to remain awake waiting for a BLE acknowledgment. It can wake, advertise, and go back to sleep.

---

## Slide 6 — Tag Hardware: Real Prototype

This slide shows the actual tag hardware.

The tag is built around the ESP32-C3-MINI-1U-N4, which provides the BLE-capable microcontroller in a compact module.

The design also includes a TPS610994 boost regulator path, an NT3H2111 NFC quick-add path, a photodiode and comparator tamper circuit, and a switched battery measurement circuit.

A major part of the hardware challenge was fitting all of those functions into a very small physical footprint while still supporting low-power behavior.

This is one reason the project became much more than just a software exercise. The tag required real schematic design, PCB layout, component selection, debugging, and tradeoff decisions across analog, digital, and RF behavior.

---

## Slide 7 — Base Station Hardware: Real Prototype

This slide shows the base-station PCB.

The base station serves a very different role from the tag.

Instead of being battery powered and asleep most of the time, it is always on. Its job is to scan continuously for BLE traffic, maintain Wi-Fi connectivity, host local status and setup services, and bridge information to both the cloud and local MQTT.

The hardware is built around the ESP32-S3-WROOM-1U-N16. It also includes USB-C power input, a CH343P serial bridge for programming and recovery, and a buck converter for the main power rail.

Architecturally, the base station is the system gateway. It ties together the tags, the server, and the user-facing interfaces.

---

## Slide 8 — Mechanical Packaging and Deployability

In addition to the electronics, I also designed the enclosures for the prototypes.

Both enclosures were designed in Autodesk Fusion and then 3D printed.

The tag and base station both use compact cylindrical forms with snap-fit style features. The tag enclosure includes a window for the photodiode, and the base-station enclosure includes PCB mounting, USB-C access, and antenna accommodation.

I wanted to include this because the project was not only about getting a PCB to function on the bench.

It was also about moving toward something more deployable, where packaging, sensor exposure, connector access, and antenna placement all matter.

---

## Slide 9 — Critical Tag Circuit Blocks

This slide highlights two critical tag circuits: the regulator path and the tamper circuit.

The regulator path ended up being one of the hardest technical parts of the project.

The main issue was not just average current consumption. On paper, the average power numbers can look reasonable. The real problem is the short transient current demand during BLE startup.

A CR2032 coin cell can look acceptable from an average-current perspective and still fail in practice because the instantaneous current demand is too high, especially when battery internal resistance and regulator response are taken into account.

In this design, even with the TPS610994 boost path and substantial output capacitance, startup behavior remained unreliable on a standard CR2032.

I also tried a new regulator last night, and that still did not solve the issue.

At this point, I think that is an important result in itself, because it suggests the problem is not just one bad regulator choice. It points more fundamentally to the combination of source limitations, transient BLE startup demand, and the realities of trying to do this from a standard coin cell on this hardware revision.

On the tamper side, the circuit uses a photodiode and nanopower comparator to detect enclosure opening or unexpected light exposure.

That part of the design did work, but the battery and regulator path remained the dominant hardware risk in the tag.

---

## Slide 10 — Firmware and Software Stack

This project also included a broad software stack.

At the lowest level, the tag firmware handles wake classification, state sampling, advertisement generation, and return to deep sleep.

The base-station firmware handles provisioning, BLE scanning, whitelist state management, MQTT publication, HTTPS server communication, and local status services.

Above that, the Flask backend provides APIs, persistence, account handling, alert logic, and browser workflows.

Then the mobile applications provide onboarding, monitoring, and notification workflows for the user.

So the software side of IntelliKeep is not just an accessory to the hardware. It is a major part of what makes the project usable as a real system.

---

## Slide 11 — User Interfaces and System Visibility

This slide shows examples of the mobile and web interfaces.

On the mobile side, the app supports authentication, tag views, provisioning, and notifications.

On the web side, the dashboard provides broader monitoring and administrative visibility.

I included these screenshots because they help demonstrate that the project does not stop at sensing or transport.

The information is actually surfaced in a way that a user can interact with, and the workflows for setup and monitoring were part of the engineering scope.

For a system like this, usability matters. A technically correct system that is difficult to configure or difficult to interpret would be much less useful in practice.

---

## Slide 12 — Measured Electrical and Communication Results

This slide summarizes several measured results.

The tag achieved an average deep-sleep current of about one point five microamps in the tested low-power condition, which is encouraging.

During active behavior, the current rises dramatically into roughly the forty-three to forty-seven milliamp range because BLE startup and transmission are much more demanding.

In open-area testing, communication between the tag and base station was reliable out to about two hundred meters.

The NFC characterization work also produced useful validation data, including about zero point five seven six microhenries of measured inductance and resonance tuned near thirteen point five six megahertz.

Together, these results gave a much clearer picture of which parts of the system were already strong and which parts still needed refinement.

---

## Slide 13 — NFC Characterization and Tuning

This slide focuses specifically on the NFC quick-add path.

The NT3H2111-based NFC circuit was designed to support quick enrollment, but in practice this required real RF tuning work.

The five-turn PCB loop had to be measured and tuned with added capacitance so that the assembled circuit landed near the intended thirteen point five six megahertz operating point.

That matters because NFC performance depends on the actual built structure, not just the schematic.

Loop geometry, IC capacitance, board parasitics, and the assembled layout all affect final behavior.

So this part of the project was not a plug-and-play feature. It required real characterization and tuning.

---

## Slide 14 — NFC Magnetic Pattern Evaluation

This slide extends the NFC discussion by showing the magnetic coupling pattern evaluation.

A vector network analyzer and a stepper-motor setup were used to measure coupling as a function of orientation.

That helped explain why phone reads were sensitive to angle and positioning.

This is useful because it goes beyond simply showing that NFC worked.

It shows that I investigated how it behaved physically and why certain orientations were stronger or weaker.

That characterization informed both the final tuning decisions and realistic expectations for onboarding behavior.

---

## Slide 15 — Main Engineering Challenges and Lessons

Several of the most important engineering lessons came from debugging and refinement.

The hardest issue overall was coin-cell power delivery during BLE bring-up.

The tag could look acceptable in terms of average current budget and still fail because of transient current demand, battery internal resistance, and regulator behavior.

At this point, my practical conclusion is that a standard CR2032 is not the right energy source for this revision if I want reliable startup behavior.

The near-term pivot I would make is to move to an LIR2032H and target about six months of battery life.

Then, in a future hardware revision, I would also move from the ESP32-C3 to the ESP32-H2, because the Bluetooth-focused device should require less current and should be a better fit for this application.

I think it is important to frame that as engineering adaptation, not failure.

The project identified a real limitation, investigated it directly, and now points toward a more realistic design path.

More broadly, one of the strongest lessons from the project is that low-power embedded systems often fail or succeed at the boundaries between hardware, firmware, and real-world operating conditions rather than in any one domain alone.

---

## Slide 16 — Validation Against Requirements

This slide connects the implementation back to the original requirements.

Most of the major requirements were satisfied.

That includes presence detection, NFC-based enrollment, tamper alert support, cloud and mobile notifications, user visibility, and BLE range.

Multi-base centralized monitoring is architecturally supported, although broader deployment validation is still future work.

Collision behavior for a small number of tags is reasonably supported through the analytical model and the system design.

The main requirement that remains only partially satisfied is long-duration battery life on a standard CR2032 cell.

At this point, I think I can explain that limitation much more clearly than I could earlier. The issue is not simply average energy budget. The issue is reliable power delivery during BLE startup from that specific battery class in this hardware context.

So overall, the project met most of its major requirements, with the main remaining risk concentrated in battery and power-delivery behavior.

---

## Slide 17 — What This Project Demonstrates

This slide summarizes what I believe the project demonstrates as a master’s-level engineering effort.

It demonstrates custom hardware design, embedded firmware, full-stack integration, practical debugging, measurement-driven evaluation, and engineering tradeoff judgment.

The project required work across hardware, firmware, backend services, mobile interfaces, and deployment-oriented design choices such as packaging and onboarding.

So in my view, IntelliKeep is successful not just because isolated parts work, but because the system as a whole works and because the difficult limitations were identified and treated honestly.

---

## Slide 18 — Path Forward

There are several realistic next steps for IntelliKeep.

Near term, I would pivot to an LIR2032H-based tag revision to make practical battery life more achievable, with a target around six months.

Longer term, I would move from the ESP32-C3 to the ESP32-H2 so the Bluetooth function can be supported with lower current demand.

Beyond the tag hardware itself, there is also room to continue pilot deployment work, certification effort, trademark and patent progress, and deeper integration with rental property management workflows.

A future hardware direction would also be a more rugged or weatherproof version of the platform.

So the path forward is not about inventing a completely different system. It is about maturing this prototype into a more deployment-ready product with a clearer hardware strategy.

---

## Slide 19 — Thank You / Questions

Thank you for your time.

I’m happy to answer any questions.

---

# Optional Q&A Script Support

## If asked: Why not just use AirTags or existing consumer trackers?

That is a fair question.

The short answer is that consumer trackers are optimized for convenience inside a closed ecosystem, while IntelliKeep was designed for a different problem.

This project was intended to support custom local gateways, cloud integration, open system behavior, and application-specific workflows for fixed-property monitoring.

So the goal was not to compete directly with a consumer tracker on convenience. The goal was to build a system in a different design space.

## If asked: What is the biggest remaining technical issue?

The clearest remaining technical issue is the battery and regulator path during BLE startup.

The problem is not average current alone. The real issue is transient current demand and reliable power delivery from a standard CR2032 in this design.

That is why my near-term path forward is to move to an LIR2032H and my longer-term path is to move to an ESP32-H2-based revision.

## If asked: Why are you confident the issue is not just one bad regulator choice?

Because I did not just stop at the first result.

I tested the original approach, investigated the transient behavior, and even tried a new regulator last night with no success.

At that point, the pattern suggests the limitation is more fundamental than one component choice. It points to the source capability and startup demand interaction.

## If asked: What is the most important engineering lesson?

The most important lesson is that average current is not enough.

In a low-power BLE system, transient behavior, battery internal resistance, regulator response, and startup dynamics can dominate whether the design works reliably.

## If asked: Why was the beacon-oriented model better?

It simplified the protocol, reduced wake time, and removed unnecessary connection-oriented complexity from the tag side.

That made it a better match for a low-power presence-detection system.

## If asked: What makes this a master’s-level project?

I would say it is the combination of system architecture, custom hardware, embedded firmware, backend services, mobile interfaces, measured evaluation, and iterative technical refinement.

This was not a narrow single-domain prototype. It was a full engineering system with real implementation, real measurement, and real tradeoff decisions.
