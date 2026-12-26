## Python: argument errors say what was wrong again

Passing a wrapped method an argument of the wrong type raised a `TypeError`
whose message named the method and the argument but had lost the reason
(`SetThetaResolution argument 1: ` and nothing after it) on Python 3.12 and
later. The reason is back: `SetThetaResolution argument 1: integer argument
expected, got float`.
