"""Docker's health check for the Python services (compose.yaml mounts this
at /healthcheck.py): healthy while the service answers HTTP at all - any
status, a 404 too - within 5 s; a refused or hung connection is not.

    python -I /healthcheck.py http://127.0.0.1:8080/
"""

import sys
import urllib.error
import urllib.request

try:
    urllib.request.urlopen(sys.argv[1], timeout=5)
except urllib.error.HTTPError:
    pass  # an answer
