#!/bin/sh
# Runs the protocol unit tests (built by the Makefile) with a timeout.
timeout 60 ./tests/test_protocol
