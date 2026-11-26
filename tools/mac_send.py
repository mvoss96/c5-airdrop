"""Send one file from a Mac to the C5 AirDrop receiver and time each step.

Runs on macOS with OpenDrop installed (it uses the Mac's awdl0 interface). The stick
takes a new random AWDL address at every start, so its link-local address is given: the
EUI-64 form of the ID that `opendrop find` lists for it.

macOS keeps an AWDL peer only while some app browses for AWDL services; an open TCP
connection alone does not count, and a long transfer breaks after about two minutes.
Keep `opendrop find` running in parallel, started about 20 s before the first send.

Usage: python mac_send.py <file> <address>
"""
import os
import sys
import time

from opendrop.client import AirDropClient
from opendrop.config import AirDropConfig

C5_PORT = 8770


def main() -> None:
    path = sys.argv[1]
    address = sys.argv[2]
    client = AirDropClient(AirDropConfig(), (address, C5_PORT))

    t0 = time.monotonic()
    name = client.send_discover()
    print(f"discover: {name!r} in {time.monotonic() - t0:.1f} s", flush=True)

    t1 = time.monotonic()
    accepted = client.send_ask(path)
    print(f"ask: accepted={accepted} in {time.monotonic() - t1:.1f} s", flush=True)

    size = os.path.getsize(path)
    t2 = time.monotonic()
    client.send_upload(path)
    secs = time.monotonic() - t2
    print(f"upload: {size} bytes in {secs:.1f} s = {size / 1024 / secs:.0f} KB/s", flush=True)


if __name__ == "__main__":
    main()
