# probe xipcheck: main.c includes the bootloader's svc/xipchk.c - rebuild when it changes
# (a rule here would become make's default goal: keep `all` the default)
.DEFAULT_GOAL := all
$(B)/xipcheck/main.o: ../svc/xipchk.c ../svc/xipchk.h
