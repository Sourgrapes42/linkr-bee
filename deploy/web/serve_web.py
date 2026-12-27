#!/usr/bin/env python3
"""Serve the Linkr Bee web terminal as a long-lived static server.

Equivalent to tools/serve_web.sh, but with a configurable bind address so it
can run behind systemd or a container on a LAN host. The browser -- not this
server -- talks to the Bee, so this process only hands out static files.

  python3 serve_web.py --bind 0.0.0.0 --port 8765

Web Bluetooth needs a secure context: open http://127.0.0.1:PORT locally, or
put the page behind HTTPS (see nginx-tls-ws.conf.example). LAN (ws://) mode
works from any plain-HTTP origin.
"""
import argparse
import functools
import pathlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer


def main() -> None:
    default_web = pathlib.Path(__file__).resolve().parents[2] / "web"
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bind", default="127.0.0.1", help="listen address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8765, help="listen port (default: 8765)")
    parser.add_argument("--directory", default=str(default_web), help="directory with index.html")
    args = parser.parse_args()

    # A burst of ~30 module requests on page load; the default backlog of 5
    # resets the surplus and leaves the terminal blank (see tools/serve_web.sh).
    ThreadingHTTPServer.request_queue_size = 128
    handler = functools.partial(SimpleHTTPRequestHandler, directory=args.directory)
    print(f"Serving Linkr Bee web terminal from {args.directory} on http://{args.bind}:{args.port}/", flush=True)
    ThreadingHTTPServer((args.bind, args.port), handler).serve_forever()


if __name__ == "__main__":
    main()

