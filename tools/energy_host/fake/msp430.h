/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Joshua Mathew, Anthony Fabian, Ethan Downey
 *
 * msp430.h - fake MSP430 device header
 *
 * Defines the header symbols TikuOS needs to compile. The values arent used.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once
#define WDTTMSEL        0x10
#define WDTSSEL__SMCLK  0
#define WDTSSEL__ACLK   0x20
