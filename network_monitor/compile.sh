#!/bin/bash
# Compile Network Performance Monitor - Client and Server

cd "$(dirname "$0")" || exit 1

echo "Building Network Performance Monitor..."
echo ""

# Compile client
echo "Compiling client (netmonitor)..."
g++ -std=c++11 -O2 -Wall -Wextra -o netmonitor network_monitor.cpp -pthread

if [ $? -eq 0 ]; then
    echo "  ✓ Client built: ./netmonitor"
else
    echo "  ✗ Client build failed"
    exit 1
fi

# Compile server
echo "Compiling server (netserver)..."
g++ -std=c++11 -O2 -Wall -Wextra -o netserver network_server.cpp -pthread

if [ $? -eq 0 ]; then
    echo "  ✓ Server built: ./netserver"
else
    echo "  ✗ Server build failed"
    exit 1
fi

echo ""
echo "Build complete!"
echo ""
echo "Quick start:"
echo "  Terminal 1: ./netserver"
echo "  Terminal 2: ./netmonitor --connect localhost --server-ping --count 5"
echo "  Terminal 2: ./netmonitor --connect localhost --send myfile.png"
