/*
 * Compile-time defaults for the Cubean PID controller.
 *
 * There is deliberately no Kconfig menu for these values: the reference
 * firmware (SkywalkerRoasterLab/Cubean/src/main.cpp) hard-codes its tunings, and
 * a build-time override is enough for bring-up:
 *
 *   idf.py build             # CUBEAN_PID_KP=12.0 etc. from this header
 *   CFLAGS+='-DCUBEAN_PID_KP=8.0' idf.py build
 *
 * Every macro is guarded with #ifndef so a -D definition always wins.
 */
#pragma once

/* Proportional, integral and derivative gains (reference firmware defaults). */
#ifndef CUBEAN_PID_KP
#define CUBEAN_PID_KP 12.0
#endif
#ifndef CUBEAN_PID_KI
#define CUBEAN_PID_KI 1.5
#endif
#ifndef CUBEAN_PID_KD
#define CUBEAN_PID_KD 5.0
#endif

/* How often the controller recomputes, in milliseconds (reference: 1 s). */
#ifndef CUBEAN_PID_SAMPLE_MS
#define CUBEAN_PID_SAMPLE_MS 1000
#endif

/* Heater output range, in percent. */
#ifndef CUBEAN_PID_OUTPUT_MIN
#define CUBEAN_PID_OUTPUT_MIN 0.0
#endif
#ifndef CUBEAN_PID_OUTPUT_MAX
#define CUBEAN_PID_OUTPUT_MAX 100.0
#endif

/* Accepted setpoint range, in degrees Celsius. The reference rejects <= 0. */
#ifndef CUBEAN_PID_SETPOINT_MIN
#define CUBEAN_PID_SETPOINT_MIN 1.0
#endif
#ifndef CUBEAN_PID_SETPOINT_MAX
#define CUBEAN_PID_SETPOINT_MAX 220.0
#endif

/* Anti-windup clamp for the accumulated integral term. */
#ifndef CUBEAN_PID_INTEGRAL_LIMIT
#define CUBEAN_PID_INTEGRAL_LIMIT 100.0
#endif

/* Plausible bean-temperature window, in degrees Celsius. */
#ifndef CUBEAN_PID_INPUT_MIN_C
#define CUBEAN_PID_INPUT_MIN_C -10.0
#endif
#ifndef CUBEAN_PID_INPUT_MAX_C
#define CUBEAN_PID_INPUT_MAX_C 300.0
#endif

/* Revert to manual and cut the heater when no fresh reading arrives. */
#ifndef CUBEAN_PID_STALE_TIMEOUT_MS
#define CUBEAN_PID_STALE_TIMEOUT_MS 3000
#endif
