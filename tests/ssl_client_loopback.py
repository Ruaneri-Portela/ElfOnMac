#!/usr/bin/env python3
"""Exercise BusyBox ssl_client against a TLS server on loopback only."""
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import threading


RESPONSE = b"ssl-client-loopback-ok\n"
REQUEST = b"ssl-client-request\n"


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} LOADER BUSYBOX.ELF")
    loader, busybox = (Path(arg).resolve(strict=True) for arg in sys.argv[1:])
    fixtures = Path(__file__).with_name("fixtures")

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.maximum_version = ssl.TLSVersion.TLSv1_2
    context.set_ciphers("ECDHE-RSA-AES128-GCM-SHA256")
    context.load_cert_chain(fixtures / "ssl_client_test_cert.pem",
                            fixtures / "ssl_client_test_key.pem")
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(10)
    port = listener.getsockname()[1]
    received = []
    server_error = []

    def serve():
        try:
            conn, _ = listener.accept()
            with conn, context.wrap_socket(conn, server_side=True) as tls:
                received.append(tls.recv(4096))
                tls.sendall(RESPONSE)
        except Exception as exc:
            server_error.append(exc)

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    client = socket.create_connection(("127.0.0.1", port), timeout=5)
    client.settimeout(None)
    fd = client.fileno()
    process = subprocess.Popen(
        ["timeout", "-k", "1", "8", str(loader), str(busybox),
         "ssl_client", "-s", str(fd), "-n", "localhost"],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        pass_fds=(fd,),
    )
    client.close()
    try:
        stdout, stderr = process.communicate(REQUEST, timeout=12)
    except subprocess.TimeoutExpired:
        process.kill()
        stdout, stderr = process.communicate()
        raise AssertionError(("ssl_client hung", stdout, stderr))
    finally:
        listener.close()
        thread.join(timeout=2)

    assert process.returncode == 0, (process.returncode, stdout, stderr,
                                     server_error)
    assert RESPONSE in stdout, (stdout, stderr)
    assert received and REQUEST in received[0], (received, server_error)
    assert not server_error, server_error
    print("ssl-client-loopback: PASS")


if __name__ == "__main__":
    main()
