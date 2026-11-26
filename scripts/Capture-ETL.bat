@echo off
pushd %~dp0
wpr -start PhantomHMD.wprp -filemode

echo Reproduce your issue now, then
pause

wpr -stop PhantomHMD.etl
popd
