#!/usr/bin/env python3
"""Réglage de l'horloge ESP32 en Bluetooth (BLE, service UART Nordic).

Le Bluetooth de l'horloge n'est actif que 5 minutes après son démarrage ou
après un appui long. Le code à 6 chiffres affiché à l'écran est demandé à la connexion.

Usage :
  python3 bt_config.py                         menu de réglage (Entrée = valeur actuelle)
  python3 bt_config.py --show                  affiche les réglages
  python3 bt_config.py day=08:30 night=20:00   modifie un ou plusieurs réglages
  python3 bt_config.py display=analog          digital | analog | button
  python3 bt_config.py format=24               heure sur 12 ou 24 h
  python3 bt_config.py -i                      mode interactif (commandes brutes)
  python3 bt_config.py --pin 123456 ...        code donné en argument

Dépendance : pip install bleak
"""
import argparse
import asyncio
import re
import sys

from bleak import BleakClient, BleakScanner

NUS_SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  # écriture vers l'horloge
NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  # notifications de l'horloge
NAME_PREFIX = "Horloge"
KEYS = ("day", "night", "display", "format")
DISPLAY_MODES = {
    "digital": "Chiffres",
    "analog": "Aiguilles",
    "button": "Au choix, par appui court sur le bouton",
}
REPLY_TIMEOUT = 4.0


class Clock:
    """Connexion à l'horloge : une commande par ligne, une ligne de réponse."""

    def __init__(self, client):
        self.client = client
        self.buffer = ""
        self.lines = asyncio.Queue()

    def on_notify(self, _sender, data):
        self.buffer += data.decode(errors="replace")
        while "\n" in self.buffer:
            line, self.buffer = self.buffer.split("\n", 1)
            if line.strip():
                self.lines.put_nowait(line.strip())

    async def send(self, command):
        await self.client.write_gatt_char(NUS_RX, (command + "\n").encode(), response=True)
        return await asyncio.wait_for(self.lines.get(), REPLY_TIMEOUT)


def parse_settings(reply):
    """"OK day=09:00 night=19:45 display=button" -> dict"""
    settings = {}
    for part in reply.removeprefix("OK").split():
        key, _, value = part.partition("=")
        if value:
            settings[key] = value
    return settings


def parse_args():
    parser = argparse.ArgumentParser(description="Réglage de l'horloge ESP32 en Bluetooth.")
    parser.add_argument("settings", nargs="*", metavar="clé=valeur",
                        help="day=HH:MM, night=HH:MM, display=digital|analog|button, format=12|24")
    parser.add_argument("-s", "--show", action="store_true",
                        help="afficher les réglages sans les modifier")
    parser.add_argument("-i", "--interactive", action="store_true",
                        help="envoyer des commandes à la main")
    parser.add_argument("-p", "--pin", help="code à 6 chiffres affiché sur l'horloge")
    parser.add_argument("-t", "--timeout", type=float, default=10.0,
                        help="durée de recherche de l'horloge en secondes (défaut : 10)")
    args = parser.parse_args()

    wanted = {}
    for item in args.settings:
        key, _, value = item.partition("=")
        if key not in KEYS or not value:
            parser.error(f"réglage invalide : {item!r} (attendu : day=HH:MM, night=HH:MM, display=..., format=12|24)")
        wanted[key] = value
    return args, wanted


async def find_clock(timeout):
    def match(device, adv):
        name = adv.local_name or device.name or ""
        return NUS_SERVICE in (uuid.lower() for uuid in adv.service_uuids) or name.startswith(NAME_PREFIX)

    print(f"Recherche de l'horloge ({timeout:.0f} s)…")
    return await BleakScanner.find_device_by_filter(match, timeout=timeout)


def normalize_time(text):
    """"8:30" -> "08:30", None si invalide"""
    match = re.fullmatch(r"(\d{1,2})[:h](\d{2})", text)
    if not match:
        return None
    hour, minute = int(match[1]), int(match[2])
    if hour > 23 or minute > 59:
        return None
    return f"{hour:02d}:{minute:02d}"


async def ask(prompt):
    return (await asyncio.to_thread(input, prompt)).strip()


async def ask_time(label, current):
    while True:
        answer = await ask(f"{label} [{current}] : ")
        if not answer:
            return current
        value = normalize_time(answer)
        if value:
            return value
        print("  Format attendu : HH:MM (ex. 08:30)")


async def menu(current):
    """Demande chaque réglage ; Entrée garde la valeur actuelle."""
    print()
    while True:
        wanted = {
            "day": await ask_time("Passage au jour  ", current["day"]),
            "night": await ask_time("Passage à la nuit", current["night"]),
        }
        if wanted["day"] < wanted["night"]:
            break
        print("  Le jour doit commencer avant la nuit.\n")

    modes = list(DISPLAY_MODES)
    print("Affichage :")
    for number, mode in enumerate(modes, 1):
        marker = "  (actuel)" if mode == current["display"] else ""
        print(f"  {number}. {DISPLAY_MODES[mode]}{marker}")
    current_number = modes.index(current["display"]) + 1
    while True:
        answer = await ask(f"Choix [{current_number}] : ")
        if not answer:
            wanted["display"] = current["display"]
            break
        if answer.isdigit() and 1 <= int(answer) <= len(modes):
            wanted["display"] = modes[int(answer) - 1]
            break
        print(f"  Tape un numéro entre 1 et {len(modes)}.")

    while True:
        answer = (await ask(f"Format de l'heure, 12 ou 24 [{current['format']}] : ")).lower().removesuffix("h")
        if not answer:
            wanted["format"] = current["format"]
            break
        if answer in ("12", "24"):
            wanted["format"] = answer
            break
        print("  Tape 12 ou 24.")
    print()
    return wanted


def print_settings(settings):
    print(f"Passage au jour   : {settings['day']}")
    print(f"Passage à la nuit : {settings['night']}")
    print(f"Affichage         : {DISPLAY_MODES.get(settings['display'], settings['display'])}")
    print(f"Format de l'heure : {settings['format']} h")


async def authenticate(clock, pin):
    """Envoie le code ; le redemande en cas d'erreur s'il n'a pas été donné en argument."""
    while True:
        code = pin or await ask("Code affiché sur l'horloge : ")
        reply = await clock.send(f"pin={code}")
        if reply.startswith("OK"):
            return
        message = reply.removeprefix("ERR").strip()
        if pin:
            sys.exit(f"Code refusé : {message}")
        print(f"  {message}")
        await asyncio.sleep(2)   # l'horloge impose 2 s entre deux essais


async def interactive(clock):
    print("Commandes : get, day=HH:MM, night=HH:MM, display=digital|analog|button, format=12|24, help. Ligne vide pour quitter.")
    while True:
        command = (await asyncio.to_thread(input, "> ")).strip()
        if not command:
            return
        try:
            print(await clock.send(command))
        except asyncio.TimeoutError:
            print("Pas de réponse.")


async def main():
    args, wanted = parse_args()

    device = await find_clock(args.timeout)
    if device is None:
        sys.exit("Horloge introuvable. Le Bluetooth n'est actif que 5 minutes après son démarrage.")

    async with BleakClient(device) as client:
        clock = Clock(client)
        await client.start_notify(NUS_TX, clock.on_notify)
        print(f"Connecté à {device.name or device.address}")
        await authenticate(clock, args.pin)

        if args.interactive:
            await interactive(clock)
            return

        reply = await clock.send("get")
        if not reply.startswith("OK"):
            sys.exit(reply)
        current = parse_settings(reply)

        if args.show:
            print_settings(current)
            return
        if not wanted:
            wanted = await menu(current)
            if all(wanted[key] == current[key] for key in KEYS):
                print("Aucun changement.")
                return

        # L'horloge refuse un jour après la nuit : si le nouveau jour dépasse
        # l'ancienne nuit, envoyer la nuit en premier.
        order = KEYS
        if "day" in wanted and wanted["day"] >= current["night"]:
            order = ("night", "day", "display", "format")

        for key in order:
            if key not in wanted or wanted[key] == current[key]:
                continue
            reply = await clock.send(f"{key}={wanted[key]}")
            if not reply.startswith("OK"):
                sys.exit(f"{key}={wanted[key]} : {reply.removeprefix('ERR').strip()}")
            current = parse_settings(reply)

        print("Réglages enregistrés :")
        print_settings(current)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except asyncio.TimeoutError:
        sys.exit("Pas de réponse de l'horloge.")
    except KeyboardInterrupt:
        pass
