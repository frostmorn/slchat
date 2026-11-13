#!/usr/bin/bash
g++ main.cpp client.cpp util.cpp -I. -lcurl -lncurses -o slchat
