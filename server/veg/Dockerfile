# The road traffic service (veg.py, mounted at /app by compose.yaml):
# Python with Pillow, which makes the road cameras' pictures the screen's
# size, and cryptography, which checks the displays' signatures.
FROM python:3.13-alpine
RUN pip install --no-cache-dir pillow==11.3.0 cryptography==45.0.7
