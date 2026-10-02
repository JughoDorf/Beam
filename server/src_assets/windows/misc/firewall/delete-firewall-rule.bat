@echo off

set RULE_NAME=Beam

rem Delete the rule
netsh advfirewall firewall delete rule name=%RULE_NAME%
