#!/usr/bin/env python3
"""Exercise the actual TCP room and game protocol with simulated GUI players."""

import argparse
import asyncio
from collections import Counter
import csv
import json
import math
import os
import signal
import struct
import subprocess
import tempfile
import time


def frame(kind, **payload):
    body = json.dumps({"v": 1, "type": kind, "payload": payload},
                      separators=(",", ":")).encode("utf-8")
    return struct.pack("!I", len(body)) + body


class Bot:
    def __init__(self, index, lobby=False):
        self.index = index
        self.lobby = lobby
        self.id = None
        self.room = None
        self.state = None
        self.error = None
        self.reader = self.writer = self.reader_task = None
        self.joined = asyncio.Event()
        self.selecting = asyncio.Event()
        self.playing = asyncio.Event()
        self.measuring = False
        self.pings = {}
        self.pings_sent = 0
        self.rtts = []
        self.snapshot_times = []
        self.first_tick = self.last_tick = None
        self.rx_bytes = 0
        self.inputs = 0

    async def connect(self, host, port):
        try:
            self.reader, self.writer = await asyncio.wait_for(
                asyncio.open_connection(host, port), timeout=5)
            self.reader_task = asyncio.create_task(self.receive())
            payload = {"nickname": f"load-{self.index}"}
            if self.lobby:
                payload["mode"] = "LOBBY"
            self.writer.write(frame("HELLO", **payload))
            await self.writer.drain()
            await asyncio.wait_for(self.joined.wait(), timeout=5)
        except (OSError, asyncio.TimeoutError) as exc:
            self.error = type(exc).__name__

    async def receive(self):
        try:
            while True:
                header = await self.reader.readexactly(4)
                length, = struct.unpack("!I", header)
                if not 1 <= length <= 65536:
                    raise ValueError("Invalid frame length")
                message = json.loads(await self.reader.readexactly(length))
                received = time.monotonic()
                if self.measuring:
                    self.rx_bytes += 4 + length
                kind, payload = message["type"], message["payload"]
                if kind == "WELCOME":
                    self.id = payload["player_id"]
                elif kind == "LOBBY_STATE" and self.lobby:
                    self.state = payload["state"]
                    if self.state == "IDLE" and not self.joined.is_set():
                        self.send(frame("MATCHMAKE"))
                    elif self.state == "QUEUED" and self.id is not None:
                        self.joined.set()
                elif kind == "ROOM_STATE":
                    self.room = payload["room_id"]
                    self.state = payload["state"]
                    if self.id is not None:
                        self.joined.set()
                    if self.state == "SELECTING":
                        self.selecting.set()
                    if self.state == "PLAYING":
                        self.playing.set()
                elif kind == "ERROR":
                    self.error = payload.get("code", "ERROR")
                    break
                elif kind == "PONG" and self.measuring:
                    sent = self.pings.pop(payload["nonce"], None)
                    if sent is not None:
                        self.rtts.append((received - sent) * 1000)
                elif kind == "GAME_SNAPSHOT" and self.measuring:
                    tick = payload["tick"]
                    if self.first_tick is None:
                        self.first_tick = tick
                    self.last_tick = tick
                    self.snapshot_times.append(received)
        except (OSError, asyncio.IncompleteReadError, ValueError, KeyError, TypeError) as exc:
            self.error = self.error or type(exc).__name__
        finally:
            self.joined.set()
            self.selecting.set()
            self.playing.set()

    def send(self, data):
        if self.error or self.writer is None or self.writer.is_closing():
            return False
        # Match the server's bounded buffering principle during an overloaded run.
        if self.writer.transport.get_write_buffer_size() > 256 * 1024:
            self.error = "client_send_backlog"
            return False
        self.writer.write(data)
        return True

    async def close(self):
        if self.writer is not None:
            self.writer.close()
            try:
                await asyncio.wait_for(self.writer.wait_closed(), timeout=2)
            except (OSError, asyncio.TimeoutError):
                pass
        if self.reader_task is not None:
            self.reader_task.cancel()
            await asyncio.gather(self.reader_task, return_exceptions=True)


# The bots stay in separate vertical lanes and aim along those lanes so that the
# room keeps simulating movement, projectiles and skills for the entire sample.
# This avoids eliminating a player halfway through a sustained-load measurement.
ELEMENT_PAIRS = (("FIRE", "WIND"), ("WIND", "EARTH"),
                 ("FIRE", "WATER"), ("WATER", "EARTH"))
AIMS = (
    (0.0, 1.0), (0.2, 0.979795897), (0.0, -1.0), (-0.2, -0.979795897),
    (0.0, -1.0), (-0.2, -0.979795897), (0.0, 1.0), (0.2, 0.979795897),
)


def packets():
    result = []
    for x, y in AIMS:
        aim = {"x": x, "y": y}
        result.append((
            frame("INPUT", dx=0, dy=1 if y > 0 else -1, aim=aim),
            frame("FIRE", aim=aim),
            tuple(frame("CAST_SKILL", slot=slot, aim=aim) for slot in ("Q", "E", "R")),
        ))
    return result


async def drive(bots, input_hz, measurement, driver_lags):
    cached = packets()
    groups = [bots[index::4] for index in range(4)]
    period = 1 / (4 * input_hz)
    due = time.monotonic()
    batch = 0
    while True:
        await asyncio.sleep(max(0, due - time.monotonic()))
        now = time.monotonic()
        if measurement["end"] is not None and now < measurement["end"]:
            driver_lags.append(max(0, now - due) * 1000)
        round_index = batch // 4
        for bot in groups[batch % 4]:
            # The aim changes on every input. Offset each player's pattern.
            action_index = (round_index // max(1, input_hz // 2) * 2
                            + round_index % 2 + bot.index) % len(cached)
            move, shot, skills = cached[action_index]
            data = move
            if (round_index + bot.index) % max(1, input_hz // 2) == 0:
                data += shot
            cycle = (round_index + bot.index) % (3 * input_hz)
            if cycle in (0, input_hz, 2 * input_hz):
                data += skills[cycle // input_hz]
            if (bot.measuring and now < measurement["end"] - 0.5
                    and (round_index + bot.index) % input_hz == 0):
                nonce = time.monotonic_ns()
                bot.pings[nonce] = time.monotonic()
                bot.pings_sent += 1
                data += frame("PING", nonce=nonce)
            if bot.send(data) and bot.measuring:
                bot.inputs += 1
        batch += 1
        # Do not emit a burst of stale input when the generator falls behind.
        due = max(due + period, now)


def percentile(values, quantile):
    if not values:
        return None
    values = sorted(values)
    return values[max(0, math.ceil(quantile * len(values)) - 1)]


def cpu_seconds():
    times = os.times()
    return times.user + times.system


def process_sample(pid):
    if pid is None:
        return None
    try:
        output = subprocess.check_output(
            ["ps", "-p", str(pid), "-o", "time=", "-o", "rss="],
            text=True, stderr=subprocess.DEVNULL, timeout=3)
        time_text, rss_text = output.split()
        days, sep, elapsed = time_text.rpartition("-")
        seconds = int(days) * 86400 if sep else 0
        for index, part in enumerate(reversed(elapsed.split(":"))):
            seconds += float(part) * 60 ** index
        return seconds, int(rss_text) / 1024
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired, ValueError):
        return None


def tick_rate(bot):
    times = bot.snapshot_times
    if len(times) < 2 or times[-1] <= times[0]:
        return 0.0
    return (bot.last_tick - bot.first_tick) / (times[-1] - times[0])


async def run_stage(args, count, pid):
    bots = [Bot(index, args.lobby) for index in range(count)]
    active = []
    traffic = None
    lag_samples = []
    measurement = {"end": None}
    try:
        # Ramp one HELLO at a time because the current listen backlog is only 4.
        # The measured period therefore evaluates sustained load, not a login burst.
        for bot in bots:
            await bot.connect(args.host, args.port)
        connected = [bot for bot in bots if bot.id is not None and not bot.error]
        async def wait_state(bot, event, error):
            try:
                await asyncio.wait_for(event.wait(), timeout=5)
            except asyncio.TimeoutError:
                bot.error = error

        if args.lobby:
            # A fresh Server pairs queued players in login/request order. A
            # final unmatched player can remain queued when capacity is odd.
            expected = connected[:len(connected) - len(connected) % 2]
            await asyncio.gather(*(wait_state(bot, bot.selecting, "pairing_timeout")
                                   for bot in expected))
        room_sizes = Counter(bot.room for bot in connected if bot.room is not None)
        paired = [bot for bot in connected if bot.room is not None and room_sizes[bot.room] == 2]
        if not args.lobby:
            await asyncio.gather(*(wait_state(bot, bot.selecting, "pairing_timeout")
                                   for bot in paired))
        for bot in paired:
            if bot.state != "SELECTING" or bot.error:
                continue
            first, second = ELEMENT_PAIRS[bot.index % len(ELEMENT_PAIRS)]
            bot.send(frame("SELECT_ELEMENTS", first=first, second=second)
                     + frame("CONFIRM_SELECTION"))

        await asyncio.gather(*(wait_state(bot, bot.playing, "selection_timeout")
                               for bot in paired if not bot.error))
        active = [bot for bot in connected if bot.state == "PLAYING" and not bot.error]
        print(f"  requested {count}; joined {len(connected)}; playing {len(active)}",
              flush=True)
        traffic = asyncio.create_task(drive(active, args.input_hz, measurement, lag_samples))
        await asyncio.sleep(args.warmup)
        cpu_before = await asyncio.to_thread(process_sample, pid)
        generator_cpu = cpu_seconds()
        start = time.monotonic()
        start_epoch_ns = time.time_ns()
        measurement["end"] = start + args.duration
        for bot in active:
            bot.measuring = True
        await asyncio.sleep(args.duration)
        end = time.monotonic()
        end_epoch_ns = time.time_ns()
        generator_cpu = cpu_seconds() - generator_cpu
        for bot in active:
            bot.measuring = False
        cpu_after = await asyncio.to_thread(process_sample, pid)
        elapsed = end - start
        if traffic.done():
            await traffic
        healthy = {bot for bot in active
                   if bot.state == "PLAYING" and not bot.error and not bot.reader_task.done()}
        rates = [tick_rate(bot) for bot in active]
        gaps = [(right - left) * 1000 for bot in active
                for left, right in zip(bot.snapshot_times, bot.snapshot_times[1:])]
        rtts = [sample for bot in active for sample in bot.rtts]
        ping_count = sum(bot.pings_sent for bot in active)
        errors = Counter(bot.error or bot.state or "not_playing"
                         for bot in bots if bot not in healthy)
        # A room can be represented by either participant's tick stream.
        room_count = len({bot.room for bot in healthy})
        return {
            "requested": count,
            "connected": len(connected),
            "playing_start": len(active),
            "playing_end": len(healthy),
            "rooms": room_count,
            "duration_s": elapsed,
            "measurement_start_unix_ns": start_epoch_ns,
            "measurement_end_unix_ns": end_epoch_ns,
            "mean_input_hz": sum(bot.inputs for bot in active) / (len(active) * elapsed) if active else 0,
            "mean_snapshot_hz": sum(len(bot.snapshot_times) for bot in active) / (len(active) * elapsed) if active else 0,
            "p5_tick_hz": percentile(rates, 0.05),
            "p95_snapshot_gap_ms": percentile(gaps, 0.95),
            "p99_snapshot_gap_ms": percentile(gaps, 0.99),
            "p95_rtt_ms": percentile(rtts, 0.95),
            "p99_rtt_ms": percentile(rtts, 0.99),
            "ping_reply_pct": 100 * len(rtts) / ping_count if ping_count else None,
            "server_cpu_pct": (100 * (cpu_after[0] - cpu_before[0]) / elapsed
                               if cpu_before and cpu_after else None),
            "server_rss_mib": cpu_after[1] if cpu_after else None,
            "driver_cpu_pct": 100 * generator_cpu / elapsed,
            "driver_p95_lag_ms": percentile(lag_samples, 0.95),
            "rx_mib_s": sum(bot.rx_bytes for bot in active) / (elapsed * 1024 ** 2),
            "errors": json.dumps(dict(errors), sort_keys=True),
        }
    finally:
        if traffic is not None:
            traffic.cancel()
            await asyncio.gather(traffic, return_exceptions=True)
        await asyncio.gather(*(bot.close() for bot in bots))


def display(row):
    def cell(key):
        value = row[key]
        return "-" if value is None else f"{value:.2f}" if isinstance(value, float) else str(value)

    keys = ("requested", "playing_end", "p5_tick_hz", "mean_snapshot_hz",
            "p95_rtt_ms", "p99_rtt_ms", "p99_snapshot_gap_ms",
            "server_cpu_pct", "driver_cpu_pct", "driver_p95_lag_ms", "errors")
    labels = ("players", "active", "tick p5 Hz", "snapshot Hz", "RTT p95 ms", "RTT p99 ms",
              "gap p99 ms", "server CPU%", "driver CPU%", "driver lag p95 ms", "errors")
    print("  " + " | ".join(f"{label} {cell(key)}" for label, key in zip(labels, keys)),
          flush=True)


async def run(args, pid):
    with open(args.csv, "w", newline="") if args.csv else tempfile.TemporaryFile(mode="w+") as output:
        writer = None
        for count in args.players:
            row = await run_stage(args, count, pid)
            if writer is None:
                writer = csv.DictWriter(output, fieldnames=row.keys())
                writer.writeheader()
            writer.writerow(row)
            output.flush()
            display(row)
            await asyncio.sleep(0.5)


async def wait_server(args, process):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError("Test server exited during startup. Check its port and build.")
        try:
            reader, writer = await asyncio.open_connection(args.host, args.port)
            writer.close()
            await writer.wait_closed()
            await asyncio.sleep(0.1)
            if process.poll() is None:
                return
        except OSError:
            await asyncio.sleep(0.05)
    raise RuntimeError("Test server did not start listening")


async def main(args):
    if args.server:
        # The child is owned by this script, and is sampled and stopped after the run.
        with tempfile.TemporaryFile(mode="w+") as log:
            command = [args.server]
            if args.profile_csv:
                command.extend(["--profile-csv", args.profile_csv])
            process = subprocess.Popen(command, stdout=log, stderr=log)
            try:
                await wait_server(args, process)
                await run(args, process.pid)
            finally:
                if process.poll() is None:
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                if process.returncode not in (0, -signal.SIGTERM):
                    log.seek(0)
                    print(log.read()[-3000:])
    else:
        await run(args, args.pid)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--lobby", action="store_true", help="Login to the lobby and request a match")
    parser.add_argument("--port", type=int, default=9000)
    parser.add_argument("--server", help="Start and measure this local arena_server binary")
    parser.add_argument("--pid", type=int, help="Measure an already running local server process")
    parser.add_argument("--players", nargs="+", type=int, default=[6, 50, 100, 200])
    parser.add_argument("--duration", type=float, default=15, help="Seconds per measured stage")
    parser.add_argument("--warmup", type=float, default=2, help="Seconds before each measurement")
    parser.add_argument("--input-hz", type=int, default=20, help="INPUT messages per player per second")
    parser.add_argument("--csv", help="Write all stage measurements as CSV")
    parser.add_argument("--profile-csv", help="Collect a local Server's per-tick profiling CSV")
    args = parser.parse_args()
    if args.profile_csv:
        if not args.server or not args.csv:
            parser.error("--profile-csv requires --server and --csv")
        if os.path.realpath(args.csv) == os.path.realpath(args.profile_csv):
            parser.error("use different paths for --csv and --profile-csv")
    if any(count < 2 or count % 2 for count in args.players):
        parser.error("player counts must be positive even integers")
    if args.duration < 2 or args.warmup < 0 or args.input_hz < 1 or not 1 <= args.port <= 65535:
        parser.error("invalid duration, warmup, input frequency or port")
    if args.server and args.pid is not None:
        parser.error("use either --server or --pid")
    if args.server and args.host not in ("127.0.0.1", "localhost"):
        parser.error("--server starts a local process; use a loopback host")
    asyncio.run(main(args))
