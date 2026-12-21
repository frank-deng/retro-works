#
#  Trumpet Winsock 2.1 Login.cmd
#
#  Copyright (C) 1994,1995 Peter R. Tattam &
#  Trumpet Software International Pty Ltd (TSI)
#  All rights reserved.
#
#  Unless TSI has given prior written consent to such use,
#  no permission is granted to distribute or otherwise make available
#  to the public modified versions of this script for commercial purposes.
#  Any permitted distribution of modified versions of the script must
#  retain the copyright notice at the start of this file and must clearly
#  identify those parts of the file which have been modified.
#
#  MODIFIED:
#  - "atz" modem init is retried up to 5 times (2 second OK timeout
#    each); abort if all 5 fail
#  - removed all terminal text-login and SLIP/PPP text-command switching
#    code; this script now only supports servers that start PPP
#    negotiation immediately after CONNECT (PAP/CHAP authentication is
#    handled by Trumpet's PPP setup, not by this script)
#  - dial loop: after "atdt" wait for CONNECT; if it times out, probe
#    for BUSY (status message only) and pause %busywait seconds before
#    redialling
#
#trace on
#
# set up some strings for dialling up
#
if ![load $number]
  if [query $number "Enter your dial up phone number"]
    save $number
  end
end
$modemsetup = "&c1&k3"
%attempts = 10

###############################################
# timeouts for various sections of the script #
###############################################
#
# timeout for busy tone... adjust this until the BUSY string is detected.
#
%busytimeout = 10
#
# time between successive busy attempts.
#
%busywait = 30
#
# time to wait for a CONNECT string to be received
#
%connecttimeout = 60
#
# time to wait until DCD is detected
#
%onlinetimeout = 60
#
#----------------------------------------------------------
#
# initialize modem
#
status "Initializing modem..."
%inits = 0
%initdone = 0
repeat
  %inits = %inits + 1
  output "atz"\13
  %initok = [input 2 OK\n]
  if %initok
    %initdone = 1
  else
    if %inits >= 5
      %initdone = 1
    end
  end
until %initdone
if ! %initok
  message "Modem is not responding"
  abort
end
#
# setup our modem commands
#
#output "at"$modemsetup\13
#if ! [input 10 OK\n]
#  message "Modem is not responding"
#  abort
#end
#
# send phone number
#
%n = 0
repeat
  %n = %n + 1
  if %n > %attempts
    message "Too many dial attempts"
    abort
  end
  status Dialling $number...(attempt %n)
  output "atdt"$number\13
  if [input %connecttimeout CONNECT]
    %ok = 1
  else
    %ok = 0
    if [input %busytimeout BUSY]
      status "The line is busy...pausing for a while"
    end
    sleep %busywait
  end
until %ok
input 2 \n
#
#  wait till it's safe to send because some modem's hang up
#  if you transmit during the connection phase
#
wait %onlinetimeout dcd
status "Connected.  PPP negotiation will start now."
sleep 1
#
# now we are finished.
#
