#!/usr/bin/bash
g++ main.cpp core.cpp net.cpp inv.cpp cmd.cpp util.cpp -I. -lcurl -lncurses -o slchat
