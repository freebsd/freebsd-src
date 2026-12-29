#!/bin/sh

base=`basename $0`

echo "1..2"

name="pkill -F <pidfile>"
pidfile=$(pwd)/pidfile.txt
sleep=$(pwd)/sleep.txt
ln -sf /bin/sleep $sleep
$sleep 5 &
sleep 0.3
chpid=$!
echo $chpid > $pidfile
pkill -f -F $pidfile $sleep
ec=$?
case $ec in
0)
	echo "ok - $name"
	;;
*)
	echo "not ok - $name"
	;;
esac

name="pkill -F <pidfile> with a non-existing process"
wait $chpid
err=$(pkill -F $pidfile 2>&1)
ec=$?
if [ $ec -eq 1 ] && [ -z "$err" ]; then
	echo "ok - $name"
else
	echo "not ok - $name"
fi

rm -f $pidfile
rm -f $sleep
