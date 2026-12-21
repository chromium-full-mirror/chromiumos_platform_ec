# How Laptop Charging Works (Charging Subsystem Overview)

This guide introduces the hardware blocks and
[Embedded Controller (EC)](./ec_terms.md#ec) firmware that power a laptop and
charge its battery. It is written for readers unfamiliar with the charging
subsystem who want a clear mental model of how electricity flows from a charger
to the system and battery before diving into detailed policy specifications or
code.

For detailed policy rules, terminology, and configuration references, see:

*   [Charging Policies](./charging_policies.md) for port selection, supplier
    priority, and boot safe mode.
*   [Charge Port Overrides and Dual-Role Swaps](./charge_port_overrides.md) for
    user/OS port overrides and dual-role power swaps.
*   [Input Current Limits, Ramping, and Host Reporting](./charge_current_limits.md)
    for input current ceilings, USB-PD transitions, and host reporting.
*   [AP Power-On Prevention Policies](./power_on_policies.md) for startup
    checks before powering on the main processor.
*   [Configuring the EC for Low-Battery Startup](./low_battery_startup.md) for
    dead-battery and low-battery startup tuning.
*   [Zephyr EC Charger](./zephyr/zephyr_charger.md) for charger IC Devicetree
    configuration.
*   [EC Acronyms and Technologies](./ec_terms.md) for definitions of hardware
    and firmware terms referenced below.

[TOC]

## The 30-Second Mental Model

Every laptop charging system solves four core jobs from left to right:

1.  **Pick one power source:** A laptop may have multiple USB-C ports or a
    barrel jack, but only **one** external source connects to the shared input
    rail ([`VIN`](./ec_terms.md#vin)) at a time so different voltages never
    short together.
2.  **Convert and regulate:** The **Charger IC** converts incoming power
    (5–28 V) into steady internal power for the laptop and carefully controls
    battery charging speed and voltage.
3.  **Power the laptop and battery separately:** The main system rail
    ([`VSYS`](./ec_terms.md#vsys)) powers the CPU and screen immediately—even
    with a dead or missing battery—while the Smart Battery decides how fast it
    can safely charge.
4.  **Coordinate everything while always awake:** The **Embedded Controller
    (EC)** stays on even when the laptop is shut down, managing ports, safety
    limits, indicator [LEDs](./ec_terms.md#led), and safe power-on.

## System Overview Diagram

![Multi-Port Laptop Charging Subsystem (Example: USB-C Port 0 Active)](./images/charging_subsystem.png)

In this example, USB-C Port 0 (65 W) is the active source feeding
[`VIN`](./ec_terms.md#vin), while USB-C Port 1 and the Barrel Jack remain
isolated (open).

*(Googlers only — optional interactive version:*
*[go/cros-ec-charging-explorer](https://goto.google.com/cros-ec-charging-explorer))*

## Power Path Components (Left to Right)

High-current electricity flows across the top half of the diagram—from external
chargers, through electronic switches and the power converter, into the battery
and main computer chip.

### USB-C Ports & External Power Sources

USB-C ports can accept wall adapters (from 15 W phone bricks up to 240 W
high-power chargers), desk docks, monitors, or accessories such as phones.

*   **[USB Power Delivery (USB-PD)](./ec_terms.md#pd):** When plugged in, a
    USB-PD charger sends a digital menu of supported voltages and currents
    (typically 5 V, 9 V, 15 V, 20 V, or up to 28–48 V on newer chargers) over
    the cable's configuration pins (`CC1`/`CC2`). A normal handshake takes
    roughly 150–400 ms.
*   **Simple USB-C fallback:** Chargers without USB-PD use a simple resistor
    signal to advertise 5 V at 0.5 A, 1.5 A, or 3 A.
*   **Multi-port arbitration:** Even if chargers are plugged into both Port 0
    and Port 1, only one port charges the laptop at a time. If both offer the
    same wattage, the EC stays on the currently active port to avoid brief power
    interruptions; if a stronger charger is plugged into Port 1, the EC switches
    cleanly over to Port 1.
*   **Simultaneous charging and powering a device:** Port 0 can draw 20 V from a
    wall charger at the same time Port 1 sends 5 V outward to charge a phone,
    because each port's input and output switches keep those voltages isolated.
*   **Good to know:** Two USB-C ports at different voltages (for example, 20 V
    and 5 V) can never connect to the shared input rail simultaneously—doing so
    shorts the adapters together. Also, if a shared multi-port wall brick drops
    the laptop's available wattage (because another device was plugged into the
    same brick), the laptop must lower its current draw within 35 ms so the
    adapter does not shut off.

### USB-C Power Delivery Controllers (PDCs)

Sitting right behind each USB-C connector is a dedicated smart chip—a
**[Power Delivery Controller (PDC)](./ec_terms.md#pdc)**—that acts as both the
protocol negotiator and the high-current electronic gatekeeper switch
([`FET`](./ec_terms.md#fet)) for that port.

*   **Negotiates and gates power:** Handles the USB-PD conversation with the
    attached adapter, reports available wattage to the EC, and opens or closes
    the port's input switch (`Sink FET`) to connect
    [`VBUS`](./ec_terms.md#vbus) to the shared input rail
    ([`VIN`](./ec_terms.md#vin)).
*   **Microsecond safety cutoffs:** Runs fast internal firmware to cut power
    immediately on over-voltage surges, short circuits, hard resets, or sudden
    unplugs—far faster than the EC could react over [`I2C`](./ec_terms.md#i2c).
*   **Break-before-make switching:** Because individual PDCs operate
    independently and do not coordinate with each other directly, EC firmware is
    responsible for enforcing the break-before-make contract—confirming Port 0's
    input switch is completely open before commanding Port 1's switch to close.
*   **Hardware variations:** Some designs use one dual-port PDC chip (such as
    TI TPS66994) for two ports, while others use one single-port chip per port
    (such as Realtek RTS5453P or ITE IT52xx). Older designs split this job
    across two separate chips: a **[TCPC](./ec_terms.md#tcpc)** (protocol) and a
    **[PPC](./ec_terms.md#ppc)** (switches).

### Barrel Jack (Dedicated DC-In)

A traditional round DC power connector (typically 19–20 V, 45 W to 180 W+) found
on reference boards and high-wattage laptops.

*   **No digital handshake:** Supplies fixed voltage as soon as it is plugged
    in—just a quick electrical debounce on a plugged-in detection pin (and
    optionally an analog sense pin to read the adapter's wattage rating).
*   **Mutual exclusion with USB-C:** Many boards include hardware blocking
    circuits so a barrel jack and a USB-C port cannot back-feed into each other.
    Before switching from USB-C to the barrel jack, the EC opens **all** USB-C
    input switches first.

### Charger IC (Main Power Converter)

The Charger IC (such as Renesas ISL9241, TI BQ25710, Richtek RT9490, or Silicon
Mitus SM5803) is the electrical workhorse between the shared input rail
([`VIN`](./ec_terms.md#vin)), the system rail ([`VSYS`](./ec_terms.md#vsys)),
and the battery ([`VBAT`](./ec_terms.md#vbat)).

*   **Buck-Boost conversion:** Converts incoming voltage to the internal system
    voltage regardless of whether the charger voltage is higher or lower:
    *   **Buck (step-down):** Lowers a higher input voltage to match the system
        rail (for example, stepping a 20 V charger down to a ~12 V system).
    *   **Boost (step-up):** Raises a lower input voltage to match the system
        rail (for example, boosting a 5 V charger up to a ~12 V system).
*   **Runs even with a dead battery
    ([NVDC — Narrow Voltage Direct Charge](./ec_terms.md#nvdc)):** Keeps the
    system rail (`VSYS`) separate from the battery (`VBAT`) with an internal
    switch. Even if the battery is completely drained (0%) or removed, the
    laptop can power up directly from wall power while trickle-charging the
    battery.
*   **Three EC-controlled limits:**
    1.  **Input Current Limit:** Protects the wall adapter from overloading.
    2.  **Charge Voltage:** Prevents lithium-ion cells from overcharging.
    3.  **Charge Current:** Controls how fast the battery charges.
*   **Turbo / Hybrid Power Boost:** If the CPU draws a brief power spike higher
    than the wall charger can supply, the Charger IC automatically borrows extra
    power from the battery so the system does not crash.
*   **Fast hardware alerts:** Drives [`ACOK`](./ec_terms.md#acok) (tells the EC
    valid external power is present) and [`PROCHOT#`](./ec_terms.md#prochot)
    (pulses the CPU to throttle down in microseconds if total power draw nears
    the limit).

### Optional 2nd Charger IC (OCPC)

Most laptops use a single Charger IC. Larger laptops with USB-C ports on both
the left and right sides sometimes add a second Charger IC—called
**[OCPC (One Charger Per Port)](./ec_terms.md#ocpc)**—near the far-side port.

*   **Why it exists:** Routing 100 W (20 V / 5 A) across the entire width of a
    motherboard wastes energy as heat. Placing a second Charger IC next to the
    far-side port converts power straight onto the shared `VSYS` rail locally.
*   **Coordinated handoff:** Because long copper traces lose a small amount of
    voltage, the EC nudges the 2nd charger's voltage slightly higher to reach
    the target battery charge current, and cleanly turns one converter off
    before enabling the other during port switches.

### Smart Battery Pack & Fuel Gauge

A laptop battery pack contains 2 to 4 lithium-ion cells plus its own embedded
microcontroller (a **fuel gauge**), a temperature sensor, and internal safety
disconnect switches.

*   **The battery sets its own safety limits:** Over a two-wire bus
    ([`SMBus`](./ec_terms.md#smbus)), the battery tells the EC its charge
    percentage, voltage, current, temperature, and the exact maximum voltage and
    current it can safely accept right now (slowing or pausing charge when too
    cold or too hot per **[JEITA](./ec_terms.md#jeita)** safety rules).
*   **Self-protection & ship mode:** The pack can disconnect its own internal
    switches during faults, and factories put new laptops into ultra-low-leakage
    **ship mode** before boxing them.
*   **Good to know:** Battery chips talk slowly and go completely silent when
    drained to 0% or freezing cold. Plugging in a charger pushes a gentle
    precharge trickle to wake the gauge up, and EC firmware must never block
    time-critical USB-C tasks waiting on battery reads.

### Main Computer Chip — AP Hardware & System Load

The main processor ([AP](./ec_terms.md#ap) / SoC), graphics, display, memory,
and power management ICs ([PMICs](./ec_terms.md#pmic)) all draw power from the
Charger IC's `VSYS` rail.

*   **Startup power surges:** Booting the main processor pulls a quick 15–45 W+
    spike. A healthy battery absorbs that spike easily; when the battery is dead
    or missing, booting while USB-C is still at 5 V (15 W) can brown out and
    reboot in a loop.
*   **Safe boot & critical shutdown:** On dead-battery or AC-only startup, the
    EC briefly holds off powering on the AP until the active USB-C port finishes
    upgrading to its full voltage contract (such as 20 V / 45 W), while adding
    zero delay when the battery is healthy. If running on battery and charge
    drops critically low or overheats, the EC forces a clean shutdown before the
    battery's safety switch cuts power abruptly.

## Common Multi-Port Scenarios at a Glance

| Scenario | Active Input | Port 0 / Port 1 Switches | What Happens Step-by-Step |
| :--- | :--- | :--- | :--- |
| **Normal USB-C Charge** | Port 0 (65 W, 20 V) | Port 0: **CLOSED**<br>Port 1: **OPEN** | Controller 0 negotiates 20 V, notifies the EC, and closes Port 0's input switch. The Charger IC converts 20 V into `VSYS` (laptop) and `VBAT` (battery). |
| **Switch to Faster Charger** | Port 0 → Port 1 (100 W) | Port 0: **OPEN**<br>Port 1: **CLOSED** | A 100 W charger is plugged into Port 1 while charging at 65 W on Port 0. The EC drops Charger IC input current, opens Port 0 completely, closes Port 1, and ramps current up to 100 W so the two chargers never touch. |
| **Charge Laptop + Phone** | Port 0 (65 W In)<br>Port 1 (5 V Out) | Port 0: **CLOSED**<br>Port 1: **5 V Out ON** (In **OPEN**) | Port 0 feeds 20 V onto `VIN` to power the laptop while Port 1 supplies 5 V to a phone. Keeping Port 1's input switch open completely isolates the 20 V and 5 V rails. |
| **Barrel Jack Active** | Barrel Jack (19–20 V) | Port 0: **OPEN**<br>Port 1: **OPEN** | The EC detects the barrel-jack plugged-in pin, opens **both** USB-C input switches so board protection hardware never clashes, and lets the barrel jack power the Charger IC. |
| **Dead-Battery Startup** | Port 0 (5 V → 20 V) | Port 0: **CLOSED**<br>Port 1: **OPEN** | With a 0% or missing battery, Port 0 wakes at 5 V and the Charger IC gently precharges the battery. The EC pauses AP power-on briefly until Port 0 upgrades to 20 V, avoiding a 5 V brownout loop. |
