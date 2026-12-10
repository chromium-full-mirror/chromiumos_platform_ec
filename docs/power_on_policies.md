# AP Power-On Prevention Policies

Before allowing the Application Processor (AP) to exit hard-off and boot, the EC
evaluates whether the combination of battery state, battery health, battery
temperature, and external charger power can sustain startup safely without
browning out or triggering an immediate safety shutdown.

For related power policies and configuration guides, see:

*   [Charging Policies](./charging_policies.md) for input power arbitration,
    active charge port selection, and Boot Safe Mode.
*   [Configuring the EC for Low-Battery Startup](./low_battery_startup.md) for
    low-battery startup tuning and configuration.
*   [Zephyr EC Charger](./zephyr/zephyr_charger.md) for charger IC
    configuration.

[TOC]

## Terminology

*   **Automatic Startup vs. User-Requested Boot**: Distinguishes an automatic AP
    power-on triggered at EC reset/startup from a boot initiated by the user
    pressing the power button. Once a power-button press is observed, the EC
    latches user-requested mode for subsequent power-on evaluations during that
    EC boot cycle.
*   **System Write-Protect (Locked vs. Unlocked Mode)**: Whether EC flash
    write-protection is active (normal production behavior, locked) or disabled
    (factory or developer mode, unlocked), which relaxes specific low-battery
    power-on checks while keeping safety and brownout guards active.
*   **Active Charger Power**: The external input power currently available on
    the active charge port selected by
    [charge management](./charging_policies.md).

## Decision Overview and Core Power Thresholds

![AP Power-On Prevention Policy](images/power_on_prevention.png "AP Power-On Prevention Policy")

Each AP power-on request is evaluated through five ordered checks:

1.  **Unconditional Safety or Readiness Blocker**: Reject immediately if the
    battery is overheated, discharging below critical shutdown level, waiting on
    non-PDC charge manager initialization, or running Servo-only without battery
    or AC.
2.  **AC-Only or Hybrid Power Threshold**: Allow boot if external charger power
    alone (or hybrid battery + AC power) meets board wattage thresholds.
3.  **Battery Absent or Too Cold to Discharge**: Reject boot when external power
    is insufficient and the battery is missing or below minimum discharging
    temperature.
4.  **Write-Protect-Disabled Override**: Allow boot on unlocked systems unless
    this is an automatic EC startup with a battery physically present.
5.  **Standalone Battery Criteria**: Allow boot if the battery is connected,
    meets minimum state of charge, passes cell-imbalance limits, and satisfies
    any custom board automatic-startup policy.

### Core Power Thresholds

Provided no unconditional safety or readiness blocker is active, the AP may
power on if **any one** of the following three power paths is satisfied:

| Power Path | Required Condition | Default Thresholds |
| :--- | :--- | :--- |
| **Battery-only** | Battery present, not disconnected/cut off, cell imbalance within limit, and not too cold to discharge. | State of charge ≥ **3%** (legacy boards may default to 2%). |
| **AC-only (batteryless / dead-battery)** | Active charger power limit meets the standalone external power threshold. Overrides a dead, missing, disconnected, cold, or imbalanced battery. | Active charger power ≥ **15 W**. |
| **Hybrid (Battery + AC)** | Battery present and not disconnected/cut off, **and** both battery charge and active charger power meet their hybrid thresholds. Overrides cold-battery and cell-imbalance blocks. | Battery ≥ **1%** **and** active charger power ≥ **15 W** (boards may set a lower AC-with-battery wattage than their batteryless wattage). |

## Battery Health, Disconnection, and Cell Imbalance

*   **Disconnected or cut-off battery**: When disconnect-revive checking is
    enabled, a battery that is still disconnected or in cut-off mode fails both
    the battery-only and hybrid (Battery + AC) checks until revived. Until then,
    external power alone must meet the AC-only threshold to allow boot.
*   **Cell voltage imbalance**: On boards that monitor per-cell voltages,
    lithium cells can appear at an acceptable pack voltage while one cell is
    nearly depleted. When battery state of charge is below the imbalance bypass
    threshold (default **5%**), the voltage spread between the highest and
    lowest cell must remain within the maximum allowed imbalance (default
    **200 mV**) for battery-only boot to succeed. Above the bypass threshold—or
    when AC-only or hybrid power thresholds are met—cell imbalance does not
    block boot.

## Battery Thermal Limits

Battery temperature gating is intentionally asymmetric between cold and hot
extremes to mirror runtime critical-battery shutdown protection:

*   **Too cold to discharge** (below the battery's minimum discharging
    temperature): Prevents battery-only boot, even when system write-protect is
    disabled, because the EC would immediately shut the AP down on battery
    alone. Attaching sufficient external power (meeting the AC-only or hybrid
    Battery + AC threshold) **overrides** the cold-battery block so the system
    can boot from AC without discharging the cold pack.
*   **Too hot** (above the battery's maximum discharging temperature):
    **Unconditionally prevents** AP power-on, even with a high-wattage AC
    adapter attached and even when write-protect is disabled, because critical
    thermal protection would immediately shut the system down.
*   **Invalid temperature readings**: If the battery temperature reading is
    unavailable or marked invalid, thermal power-on prevention does not trigger.
*   **Dynamic battery profiles**: Thermal limits update dynamically once battery
    identification loads the attached battery pack's specifications.

## Unconditional Safety and Readiness Guards

Even if normal power or write-protect rules would otherwise allow boot, the EC
blocks AP power-on under any of these conditions:

*   **Critical low-battery shutdown state**: If the system is actively
    discharging on battery with a valid state of charge below the critical
    shutdown threshold (default **3%**), power-on attempts are ignored because
    the system would immediately shut down again.
*   **No-battery brownout guard**: If no battery is present (logically absent,
    or physically absent while external power is attached on non-PDC boards), AP
    power-on is blocked unless external power meets the full AC-only batteryless
    threshold. This guard applies even when write-protect is disabled to prevent
    brownouts during batteryless boot.
*   **Uninitialized charge manager gate (non-PDC systems)**: On non-PDC systems
    with external power present, AP power-on is blocked until charge manager
    finishes initializing its input current limit. (PDC systems rely on
    dead-battery contract negotiation and startup polling windows instead.)
*   **Bring-up Servo-only guard**: On unlocked bring-up builds, if neither a
    battery nor external AC power is present (for example, when a debug Servo
    powers the EC solely to flash firmware), AP power-on is blocked.

## Factory Override and Board-Specific Startup Policies

*   **Write-protect-disabled (factory) override**: When system write-protect is
    disabled, low-battery state-of-charge and cell-imbalance checks are bypassed
    **except** during automatic EC startup when a battery is physically present.
    Pressing the power button latches user-requested mode for the rest of the EC
    boot cycle, allowing unlocked low-battery boot while still enforcing
    thermal, no-battery brownout, uninitialized charge manager, and Servo-only
    guards.
*   **Board-specific automatic startup prevention**: Boards may enable a custom
    policy that inhibits automatic EC startup whenever AC power is below the
    batteryless threshold, even if battery thresholds are met. Pressing the
    power button (or supplying sufficient AC power) bypasses this custom
    automatic-startup restriction.

## Startup Polling Windows and Simplified Platforms

Because charger detection, battery fuel-gauge reads, and USB-PD negotiation take
time after EC reset, AP startup polls power readiness before giving up:

*   **Standard AP startup sequencing**: Polls power readiness every **100 ms**
    for up to **4 seconds** (40 attempts) before inhibiting startup.
*   **x86 power-button initialization**: Polls every **100 ms** for up to
    **4 seconds** on PDC systems (or **1 second** on non-PDC systems), measured
    from power-button task start rather than EC reset so extended recovery
    button holds do not exhaust the timeout prematurely. On timeout, the power
    button state machine returns to idle. On x86 platforms where an initial
    startup is inhibited by low battery, the EC may automatically re-attempt AP
    startup once the battery state of charge rises to an eligible level.
*   **ARM startup sequencing**: Polls every **200 ms** for **1.5 to 2.2
    seconds** depending on the SoC family.
*   **Simplified platforms**: Platforms without full charger and battery
    management tasks evaluate a simplified subset check that allows boot
    whenever either the minimum battery state-of-charge threshold or the minimum
    AC power threshold is met (or immediately on fixed-AC systems without charge
    management).

## Post-EC Firmware Kernel Boot Gate

Some platforms can safely run read-only AP firmware and EC software sync on a
modest charger (such as 15 W) but need higher negotiated USB-PD power (or
sufficient battery charge) before booting the full OS kernel:

*   On locked systems configured with separate kernel-boot thresholds, the EC
    asserts a limited-power status flag whenever the battery is absent or below
    the kernel battery threshold **and** active charger power is below the
    kernel charger wattage threshold.
*   After EC software sync completes, AP boot firmware polls this flag for up to
    **3 seconds** and shuts the device down if power remains insufficient. On
    unlocked systems or boards without kernel-boot thresholds configured, kernel
    startup is allowed immediately. See
    [Configuring the EC for Low-Battery Startup](./low_battery_startup.md) for
    platform tuning guidance.

## Example Startup Scenarios

Assume a locked Chromebook using default thresholds (3% minimum battery, 15 W
minimum batteryless AC, 2% safe-mode exit threshold):

1.  **Dead battery (0% SoC) with a weak 7.5 W USB-C charger**:
    *   Charge manager starts in
        [Boot Safe Mode](./charging_policies.md#boot-safe-mode) and keeps the
        7.5 W sink path intact so the battery can trickle-charge without
        browning out.
    *   AP power-on prevention blocks AP boot because neither the 3% battery
        threshold nor the 15 W AC threshold is met. Once the battery charges to
        an eligible level, the AP may boot.
2.  **Dead battery (0% SoC) with a 45 W USB-PD charger**:
    *   Within the startup polling window, USB-PD negotiates 45 W (≥ 15 W).
    *   AP power-on prevention allows boot via the AC-only path while
        [Boot Safe Mode](./charging_policies.md#boot-safe-mode) and
        [sticky-port rules](./charging_policies.md#sticky-port-when-battery-is-disconnected-or-cut-off)
        protect against port-switch brownouts until the battery reaches 2% and
        settles for 500 ms.
3.  **Battery at 50% SoC, but too cold to discharge (-10 °C)**:
    *   On battery alone, AP power-on prevention blocks boot (even if
        write-protect is disabled) to avoid an immediate cold-discharge
        shutdown.
    *   Plugging in a 45 W charger satisfies the AC-only threshold and overrides
        the cold-battery block, allowing the device to boot on AC.
4.  **Overheated battery (above maximum discharging temperature)**:
    *   AP power-on prevention unconditionally blocks boot even with a 65 W
        charger attached until the battery cools back into its safe temperature
        range.
