#!/usr/bin/env python3
"""TCP integration test for a fresh Server configured for six players."""

import argparse
from contextlib import ExitStack
import json
import socket
import struct
import subprocess
import time


def frame(kind, **payload):
    body = json.dumps({"v": 1, "type": kind, "payload": payload}).encode()
    return struct.pack("!I", len(body)) + body


class Peer:
    def __init__(self, connection):
        self.connection = connection
        self.stream = connection.makefile("rb")
        self.id = None

    def send(self, kind, **payload):
        self.connection.sendall(frame(kind, **payload))

    def read(self):
        header = self.stream.read(4)
        assert len(header) == 4, "Server disconnected before sending a frame"
        size, = struct.unpack("!I", header)
        assert 1 <= size <= 65536
        return json.loads(self.stream.read(size))

    def expect(self, kind, predicate=lambda _: True):
        for _ in range(300):
            message = self.read()
            if message["type"] == kind and predicate(message["payload"]):
                return message["payload"]
            assert message["type"] != "ERROR", message
        raise AssertionError(f"{kind} not received")

    def lobby(self, state):
        return self.expect("LOBBY_STATE", lambda payload: payload["state"] == state)

    def room(self, state):
        return self.expect("ROOM_STATE", lambda payload: payload["state"] == state)

    def ping(self):
        self.send("PING", nonce=123)
        assert self.expect("PONG")["nonce"] == 123

    def queue(self):
        self.send("MATCHMAKE")
        self.lobby("QUEUED")

    def return_to_lobby(self):
        self.send("RETURN_TO_LOBBY")
        self.lobby("IDLE")

    def quit(self):
        self.send("LEAVE")
        try:
            self.stream.read()
        except ConnectionResetError:
            pass
        self.close()

    def close(self):
        self.stream.close()
        self.connection.close()


def match(first, second):
    left = first.room("SELECTING")
    right = second.room("SELECTING")
    assert left == right, (left, right)
    assert {player["id"] for player in left["players"]} == {first.id, second.id}
    assert all(player["first"] == "NONE" and player["second"] == "NONE"
               and not player["confirmed"] for player in left["players"])
    return left["room_id"]


def start_game(first, second):
    for peer, elements in ((first, ("FIRE", "WIND")), (second, ("WATER", "EARTH"))):
        peer.send("SELECT_ELEMENTS", first=elements[0], second=elements[1])
        peer.send("CONFIRM_SELECTION")
    left = first.room("PLAYING")
    right = second.room("PLAYING")
    assert left == right
    assert left["game"]["tick"] == 0
    return {player["id"]: player["position"] for player in left["game"]["players"]}


def run(args):
    with ExitStack() as stack:
        if args.server:
            child = subprocess.Popen([args.server], stdout=subprocess.DEVNULL)
            stack.callback(child.wait, 5)
            stack.callback(lambda: child.terminate() if child.poll() is None else None)

        def connect():
            for _ in range(50):
                try:
                    connection = socket.create_connection((args.host, args.port), timeout=6)
                    break
                except ConnectionRefusedError:
                    time.sleep(.1)
            else:
                raise RuntimeError("Server did not start")
            peer = Peer(connection)
            stack.callback(peer.close)
            return peer

        def login(name, lobby=True):
            peer = connect()
            payload = {"nickname": name}
            if lobby:
                payload["mode"] = "LOBBY"
            peer.send("HELLO", **payload)
            peer.id = peer.expect("WELCOME")["player_id"]
            if lobby:
                peer.lobby("IDLE")
                # Idle players have no room messages, but can exchange PING/PONG.
                peer.send("PING", nonce=1)
                response = peer.read()
                assert response["type"] == "PONG" and response["payload"] == {"nonce": 1}
            return peer

        a, b, c, d, e, f = [login(name) for name in "ABCDEF"]
        assert len({peer.id for peer in (a, b, c, d, e, f)}) == 6

        excess = connect()
        excess.send("HELLO", nickname="Full", mode="LOBBY")
        assert excess.expect("ERROR")["code"] == "SERVER_FULL"
        excess.close()

        a.queue()
        a.queue()  # duplicate requests must not enter the queue twice
        a.send("CANCEL_MATCHMAKE")
        a.lobby("IDLE")
        b.send("MATCHMAKE", room_id=999)
        assert b.expect("ERROR")["code"] == "INVALID_PAYLOAD"
        b.queue()
        b.ping()
        c.queue()
        room_bc = match(b, c)

        d.queue()
        a.queue()
        room_da = match(d, a)
        e.queue()
        f.queue()
        room_ef = match(e, f)
        assert room_bc < room_da < room_ef

        # Cancellation can race with pairing. Both clients return to the lobby
        # before a new selection begins and retain their IDs.
        c.send("CANCEL_MATCHMAKE")
        c.lobby("IDLE")
        assert b.lobby("IDLE")["reason"] == "OPPONENT_LEFT"
        b.queue()
        c.queue()
        room_bc = match(b, c)
        assert room_bc > room_ef

        for first, second in ((b, c), (d, a), (e, f)):
            start_game(first, second)

        # Each occupied FINISHED room retains one member. Three other players
        # may queue while room capacity is full, and must not create partial rooms.
        for leaving, remaining in ((a, d), (c, b), (f, e)):
            leaving.return_to_lobby()
            ended = remaining.room("FINISHED")
            assert not ended["game"]["combat_ended"]
            leaving.queue()
            leaving.ping()

        # Releasing a room lets the first two queued players match immediately.
        b.return_to_lobby()
        new_room = match(a, c)
        assert new_room > room_bc
        f.ping()

        # A disconnected queued player cannot become a ghost opponent.
        f.quit()
        b.queue()
        d.return_to_lobby()
        d.queue()
        second_room = match(b, d)
        assert second_room > new_room
        e.return_to_lobby()
        e.send("CONFIRM_SELECTION")
        assert e.expect("ERROR")["code"] == "NOT_IN_ROOM"
        e.ping()

        # Combat and rematch still use the original room/game protocol.
        initial = start_game(a, c)
        direction = 1 if initial[a.id]["x"] < initial[c.id]["x"] else -1
        aim = {"x": direction, "y": 0}
        # Legacy FIRE is ignored, including during an active match.
        a.send("FIRE", aim=aim)
        a.send("INPUT", dx=direction, dy=0, aim=aim)
        moved = a.expect("GAME_SNAPSHOT", lambda snapshot:
                         any(player["id"] == a.id and player["x"] != initial[a.id]["x"]
                             for player in snapshot["players"]))
        assert not moved["projectiles"], "disabled FIRE produced a projectile"
        a.expect("GAME_SNAPSHOT", lambda snapshot:
                 any(player["id"] == a.id and abs(player["x"] - initial[c.id]["x"]) <= 120
                     for player in snapshot["players"]))
        a.send("INPUT", dx=0, dy=0, aim=aim)
        for slot in ("Q", "E", "R"):
            a.send("CAST_SKILL", slot=slot, aim=aim)
        for peer in (a, c):
            result = peer.room("FINISHED")
            assert result["game"]["combat_ended"] and result["game"]["winner_id"] == a.id
        a.send("REMATCH")
        a.room("FINISHED")
        c.room("FINISHED")
        c.send("REMATCH")
        assert match(a, c) == new_room
        a.return_to_lobby()
        c.lobby("IDLE")

        for peer in (a, b, c, d, e):
            peer.quit()

        # Legacy HELLO still auto-assigns to a WAITING room. Lobby players fill
        # the smallest available room before creating a new one.
        old_a, old_b = login("old-A", False), login("old-B", False)
        first_room = old_a.room("WAITING")["room_id"]
        old_a.room("SELECTING")
        old_b.room("SELECTING")
        old_c, old_d = login("old-C", False), login("old-D", False)
        second_room = old_c.room("WAITING")["room_id"]
        old_c.room("SELECTING")
        old_d.room("SELECTING")
        old_b.quit()
        old_d.quit()
        old_a.room("WAITING")
        old_c.room("WAITING")
        new_a, new_b = login("new-A"), login("new-B")
        new_a.queue()
        assert match(old_a, new_a) == first_room
        new_b.queue()
        assert match(old_c, new_b) == second_room
        for peer in (old_a, old_c, new_a, new_b):
            peer.quit()

        print("PASS: lobby login, FIFO, cancellation, capacity, disconnects, requeue, combat, rematch, legacy matching")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", help="Start this Server executable")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9000)
    run(parser.parse_args())
