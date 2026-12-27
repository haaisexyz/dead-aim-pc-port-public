@echo off
setlocal
pushd "%~dp0"
set "RDA_DLSS=1"
set "RDA_UNCAPPED="
set "RDA_INTERP=0"
set "RDA_POSE_120="
"bin\rda_jogo.exe" %*
popd

