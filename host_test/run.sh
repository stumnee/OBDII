#!/usr/bin/env bash
# Builds the protocol layers against a simulated car and runs the tests.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
g++ -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined \
  -I../src test_main.cpp fake_car.cpp ../src/fake_ecu/vehicle_sim.cpp \
  ../src/isotp.cpp ../src/obd.cpp -o build/host_tests
./build/host_tests
