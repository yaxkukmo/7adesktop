#!/bin/ksh
PATH=$HOME/bin:/bin:/sbin:/usr/bin:/usr/sbin:/usr/X11R6/bin:/usr/local/bin:/usr/local/sbin
userresources=$HOME/.Xresources
usermodmap=$HOME/.Xmodmap
sysresources=/etc/X11/xinit/.Xresources
sysmodmap=/etc/X11/xinit/.Xmodmap

export XCURSOR_THEME=7a
export XCURSOR_SIZE=35

if [ -f $sysresources ]; then
    xrdb -merge $sysresources
fi

if [ -f $sysmodmap ]; then
    xmodmap $sysmodmap
fi

if [ -f $userresources ]; then
    xrdb -merge $userresources
fi

if [ -f $usermodmap ]; then
    xmodmap $usermodmap
fi

xset b off
xset fp+ /usr/local/share/fonts/terminus
xset fp+ /usr/local/share/fonts/sgi-fonts
xset fp rehash 
export LANG=pl_PL.UTF-8
setxkbmap pl
setxkbmap -option caps:none
urxvtd -q -f -o &
~/.7a/background &
7aclock -title Clock -date -noseconds -noring -geometry 190x190+0+0 &
7aweather -geometry 180x150+0-416 Gdańsk &
7abiff -geometry 190x95+0-71 -bg \#033535 -fg \#a59f80 &
7aexit -name "Exit" -geometry 190x70+0-0 &

7atodo -name Todo -title Todo -geometry 300x213-12+245&
7acal -name Calendar -title Calendar -geometry 300x213-12+502&
7asensors -name Monitors -title Monitors  -geometry 300x108-12-210 &
7aping -name ping -title "Host Checker" -geometry 300x120-12-34 192.168.0.1 192.168.0.2 192.168.0.3 192.168.0.4 &

7anotify "UNIX Workstation Ready to Work" &
exec fvwm3
