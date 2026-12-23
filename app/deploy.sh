#!/bin/bash
# Run on the PC from Git Bash, at home: copies the app to the router and runs the installer.
# You type the router password yourself (asked twice: copy, then install).
set -euo pipefail
cd "$(dirname "$0")"
ROUTER="${1:-root@192.168.1.1}"
tar czf - router web | ssh "$ROUTER" 'rm -rf /tmp/myhome && mkdir -p /tmp/myhome && tar xzf - -C /tmp/myhome'
ssh -t "$ROUTER" 'sh /tmp/myhome/router/install.sh'
