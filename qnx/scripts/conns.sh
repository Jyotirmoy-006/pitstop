#!/bin/sh
# On the QNX target: how many TCP connections telemd holds on port 8080.
echo "established on :8080: $(netstat -an 2>/dev/null | grep '\.8080 ' | grep -c ESTABLISHED)"
pidin -p telemd 2>/dev/null | head -3
