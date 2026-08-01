# Final Reflection

**Dawson Semonasky**  
**EEL 4775 — Real-Time Systems**

## What I Would Do Differently

If I were starting this course again, I would try to organize all of the applications around one complete system from the beginning. At first, I mostly looked at each application as its own assignment. By the time I reached the capstone, I realized that the scheduling work, interrupt testing, synchronization, and communication methods all answer different questions within the same embedded system.

For this project, the medical theme helped bring those ideas together. A patient monitor cannot just collect a number. It may have to sample a signal, analyze the result, update a display, send an alert, and log information. All of those tasks matter, but they do not have the same deadline or priority.

I would also plan my task priorities and communication methods before writing as much of the code. A big part of real-time systems is choosing how the pieces should communicate. A queue, event group, mutex, semaphore, and direct task notification may all move or protect information, but they are not meant for the exact same situations. Planning those contracts earlier would have made the system easier to build and explain.

Another change I would make is collecting proof earlier. It is not enough for the simulation to appear to work. I need evidence such as heartbeat counters, queue depth, maximum execution times, and interrupt latency. In the future, I would decide what evidence I need before I begin the test instead of trying to collect everything at the end.

## What Was Harder Than Expected

My biggest challenge appeared in App 3. I had to figure out the best way to reduce the delay between an interrupt occurring and a task responding. I compared a binary semaphore with a direct task notification.

A binary semaphore works like an on-and-off signal that a task can wait for. Once the semaphore is given, the waiting task is allowed to continue. A direct task notification sends the signal directly to one specific task and tells that task that an event has occurred.

I figured out through printing and comparing the response times that the direct task notification usually had less latency because it had less overhead. The difficult part was not only getting both methods to work. The harder part was understanding why one method fit this particular situation better.

That became one of the biggest lessons of the class. One RTOS function is not always better for every problem. A direct task notification works well when one event needs to wake one specific task quickly. A queue is better when actual data needs to be transferred. An event group is useful when multiple system conditions can be active at the same time. A mutex is needed when tasks share data that must stay consistent.

It was also harder than expected to understand the split between the top half and bottom half of an interrupt. My first instinct would have been to do most of the response directly in the interrupt service routine. This course taught me that the ISR should do only the immediate work and then wake a normal task to handle logging, calculations, and other longer operations.

## Most Valuable Thing I Learned

The most valuable thing I learned is that real-time systems are not defined only by speed.

A system could be very fast most of the time, but if it misses one important deadline, it can still fail. Real-time design is more about predictability, organization, and making sure the correct task completes within the required time.

Personally, I think organization is one of the most important parts of real-time systems. Tasks need defined priorities. Shared information needs protection. Interrupt work needs to be separated from longer task work. Communication methods need to match the type of information being passed. Failures need a planned response.

The heartbeat counters and timing measurements made this lesson easier to see. A serial monitor showing changing text does not automatically prove the system is correct. The heartbeat values show that the tasks continue running. The queue depth shows whether the producer and consumer are staying balanced. The latency measurement shows how quickly the task responds after the interrupt. The WCET values show the longest task execution observed during the test.

## How I Expect to Use This Beyond the Class

I plan on going into the medical field, and this course made me realize how important real-time systems are in medical devices. Pulse monitors, heart monitors, patient call buttons, and many other devices depend on work being completed in the correct order and at the correct time.

For example, a heart monitor may need to detect the heart rate, display the signal, analyze the pulse, and determine whether anything is wrong. If an abnormal condition is detected, the system has to decide what action is most important. Updating the screen, sending an alert, and logging the data may all be necessary, but the alert should have a higher priority than a background display or logging task.

My final capstone models that idea. The patient values are simulated, but the scheduling, interrupt handling, task communication, fault detection, degraded mode, and timing measurements are running live in the ESP32 simulation.

This project also gave me a better way to talk about my work in an interview. Instead of only saying that I used an ESP32 and FreeRTOS, I can explain why I selected each communication method, how I kept the ISR short, how I assigned priorities, how I measured latency, and how the system responded when a sensor fault was injected.

A production medical device would require real sensors, target-hardware testing, electrical protection, watchdogs, formal verification, and regulatory validation. This project is only an educational prototype, but it taught me how much planning and organization goes into making a real-time system predictable.
