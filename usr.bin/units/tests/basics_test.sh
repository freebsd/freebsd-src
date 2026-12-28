#!/bin/sh

base=`basename $0`

echo "1..7"

assert_equals() {
    testnum="$1"
    expected="$2"
    fn="$3"
    if [ "$expected" = "$($fn)" ]
    then
        echo "ok $testnum - $fn"
    else
        echo "not ok $testnum - $fn"
    fi
}

assert_equals 1 1 "units -t ft ft"
assert_equals 2 12 "units -t ft in"
assert_equals 3 0.083333333 "units -t in ft"
assert_equals 4 1.6021766e-19 "units -t e coul"
assert_equals 5 6.0221408e+23 "units -t mole 1"
assert_equals 6 1.380649e-23 "units -t k joule/K"
assert_equals 7 1 "units -t faraday e-mole"
