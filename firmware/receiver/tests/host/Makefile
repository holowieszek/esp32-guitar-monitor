# Host tests of the portable core.  make -j4 -O test | make plc | make e2e | make setup
CORE := ../../components/gm_core
SRC  := $(wildcard $(CORE)/*.c)
CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -Wno-override-init -Werror -I$(CORE)/include
SAN := -fsanitize=address,undefined -fno-sanitize-recover=all

all: build/test_core build/test_link build/test_plc build/udp_receiver
build/test_core: test_core.c $(SRC) $(wildcard $(CORE)/include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) test_core.c $(SRC) -lm -o $@
build/test_link: test_link.c $(SRC) $(wildcard $(CORE)/include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) $(SAN) test_link.c $(SRC) -lm -o $@
build/test_plc: test_plc.c $(CORE)/gm_plc.c $(wildcard $(CORE)/include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) test_plc.c $(CORE)/gm_plc.c -lm -o $@
build/udp_receiver: udp_receiver.c $(SRC) $(wildcard $(CORE)/include/*.h)
	@mkdir -p build
	$(CC) $(CFLAGS) udp_receiver.c $(SRC) -lm -o $@
GROUPS := 0 1 2 3 4 5 6 7 8 9 10
test: $(GROUPS:%=group%) link plc
	@echo "all test groups passed"
group%: build/test_core
	@./build/test_core $*
link: build/test_link
	@./build/test_link
plc: build/test_plc
	@./build/test_plc guitar_demo.wav
e2e: build/udp_receiver
	python3 e2e_loopback.py
setup:
	python3 test_wifi_setup.py
clean:
	rm -rf build
.PHONY: all test link plc e2e setup clean
