#!/usr/bin/env python3
"""Génère convoyeur.asc à partir de la DBC fictive voisine, sans dépendance."""

from pathlib import Path
import random
import re


def crc8(data):
    crc = 0xFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ (0x1D if crc & 0x80 else 0)) & 0xFF
    return crc ^ 0xFF


def put(data, signal, value):
    start, size, little, scale, offset = signal
    raw = round((value - offset) / scale) & ((1 << size) - 1)
    bit = start
    for i in range(size):
        source = i if little else size - 1 - i
        data[bit // 8] |= ((raw >> source) & 1) << (bit % 8)
        bit = bit + 1 if little else (bit + 15 if bit % 8 == 0 else bit - 1)


def main():
    folder = Path(__file__).resolve().parent
    messages = {}
    for line in (folder / "convoyeur.dbc").read_text(encoding="latin-1").splitlines():
        words = line.split()
        if line.startswith("BO_ "):
            identifier = int(words[1])
            message = {"name": words[2][:-1], "size": int(words[3]),
                       "node": words[4], "period": 1000, "signals": {}}
            messages[identifier] = message
        elif line.startswith(" SG_"):
            match = re.match(r" SG_ (\w+)(?: (?:M|m\d+))? : (\d+)\|(\d+)@([01])[+-] "
                             r"\(([^,]+),([^)]+)\)", line)
            if not match:
                raise ValueError(f"Signal illisible : {line}")
            name, start, size, little, scale, offset = match.groups()
            message["signals"][name] = (int(start), int(size), little == "1",
                                          float(scale), float(offset))
        elif line.startswith('BA_ "GenMsgCycleTime" BO_'):
            messages[int(words[3])]["period"] = int(words[4].rstrip(";")) or 1000

    rng = random.Random(20270101)
    events = []
    for identifier, message in messages.items():
        for index, nominal in enumerate(range(0, 10000001, message["period"] * 1000)):
            time_us = max(0, min(10000000, nominal + rng.randint(-200, 200)))
            events.append((time_us, identifier, index))
    events.sort()
    lines = ["date Fri Jan 1 00:00:00 2027", "base hex timestamps absolute",
             "internal events logged", "// Trace fictive : convoyeur de test sur 10 secondes.",
             "Begin Triggerblock", "Start of measurement"]
    counters = dict.fromkeys(messages, 0)
    for time_us, identifier, index in events:
        message = messages[identifier]
        time = time_us / 1000000
        speed = 0.4 * min(time, 10 - time)
        position = 0.2 * time**2 if time <= 5 else 10 - 0.2 * (10 - time)**2
        moving = speed > 0.001
        values = {
            "ModuleState": 2 if moving else 1, "AliveCounter": index % 256,
            "SupplyVoltage": 24, "SoftwareVersion": 0x0102,
            "BeltSpeed": speed, "BeltPosition": position,
            "MotorTemperature": 25 + time, "AmbientTemperature": 22,
            "BeltLoad": 100, "DiagPage": index % 3,
            "MotorState": 2 if moving else 0, "BrakeState": int(moving),
            "MotorCurrent": speed * 10, "MotorSpeed": speed * 1000,
            "RequestedState": int(moving), "BrakeRelease": int(moving),
            "TargetSpeed": speed, "SpeedRamp": 0.4,
            "SettingPage": index % 2, "OperatingMode": 1,
            "EmergencyStop": 0, "MachineHours": 100 + time / 3600,
            "HeartbeatCounter": index % 256, "ControllerReady": 1,
            "SequenceNo": counters[identifier] % 16,
        }
        if index % 3 == 0:
            values["OperatingHours"] = 100 + time / 3600
        elif index % 3 == 1:
            values.update(ErrorCode=0, ErrorCount=0)
        else:
            values["SensorSerial"] = 12345678
        if index % 2 == 0:
            values.update(MaxSpeed=2, MaxCurrent=50)
        else:
            values.update(StartDelay=100, StopDelay=100)
        data = bytearray(message["size"])
        for name, signal in message["signals"].items():
            if name in values:
                put(data, signal, values[name])
        if "Crc" in message["signals"]:
            put(data, message["signals"]["Crc"], crc8(data[:7]))
        counters[identifier] += 1
        address = f"{identifier & 0x1FFFFFFF:08X}x" if identifier & 0x80000000 else f"{identifier:03X}"
        payload = " ".join(f"{byte:02X}" for byte in data)
        lines.append(f"{time:.6f} 1 {address} Rx d {len(data)} {payload} // {message['node']}")
    lines.append("End TriggerBlock")
    (folder / "convoyeur.asc").write_text("\n".join(lines) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
