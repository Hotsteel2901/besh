# besh — bash-compatible shell
# ================================================================

CC      := gcc
CFLAGS  := -Wall -Wextra -O2 -g
LDFLAGS :=
LDLIBS  :=

SRCS    := main.c arithmetic.c runtime.c unicode.c memory.c format.c lexer.c parser.c executor.c builtins.c expand.c
OBJS    := $(SRCS:.c=.o)
TARGET  := besh

.PHONY: all clean run test test-diff test-interactive test-asan asan

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

%.o: %.c shell.h lexer.h
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET) fuzz-lexer

run: $(TARGET)
	./$(TARGET)

# --- sanitizer build ------------------------------------------------
# The test suite only proves that besh *agrees* with bash; it cannot see a
# buffer overrun that happens to produce the right bytes.  Several real
# defects were found only under ASan, so this target exists to keep the
# option in reach.
ASAN_FLAGS := -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer
asan:
	$(MAKE) clean
	$(MAKE) CFLAGS="-Wall -Wextra $(ASAN_FLAGS)" LDFLAGS="-fsanitize=address,undefined"
	@echo "built ./$(TARGET) with ASan+UBSan"

# --- tests -----------------------------------------------------------
# test-diff        cases run under both bash and besh; outputs diffed
# test-interactive interactive line-editor / history / completion checks
# test             both of the above, plus a few illustrative one-liners
test-diff: $(TARGET)
	@tests/run.sh

test-interactive: $(TARGET)
	@python3 tests/interactive.py

test: $(TARGET)
	@echo "=== Differential suite (bash vs besh) ==="
	@tests/run.sh
	@echo ""
	@echo "=== Interactive suite (line editor, history, completion) ==="
	@python3 tests/interactive.py
	@echo ""
	@echo "=== Showcase ==="
	@echo "--- process substitution ---"
	@echo 'cat <(echo from-a-psub)' | ./$(TARGET)
	@echo "--- brace group + compound redirection ---"
	@echo '{ echo one; echo two; } > /tmp/besh_demo.txt; cat /tmp/besh_demo.txt; rm -f /tmp/besh_demo.txt' | ./$(TARGET)
	@echo "--- fd duplication (redirect stdout onto stderr) ---"
	@printf 'echo to-stderr >&2\n' | ./$(TARGET) 2>&1
	@echo "--- command_not_found_handler ---"
	@printf 'command_not_found_handler() { echo "hint: run \\"help\\" first" >&2; return 127; }\nno_such_cmd_here\n' | ./$(TARGET) 2>&1 || true
	@echo "--- programmable completion ---"
	@echo 'complete -W "alpha beta" demo; complete -p; compgen -W "alpha beta" -- al' | ./$(TARGET)
	@echo ""
	@echo "=== All tests done ==="


.PHONY: test-compat fuzz-lexer test-asan
test-compat: $(TARGET)
	python3 tests/compat.py

test-asan: asan
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 tests/run.sh -v
	python3 tests/compat.py

fuzz-lexer:
	$(CC) -I. -O1 -g -fsanitize=fuzzer,address,undefined lexer.c memory.c tests/fuzz_lexer.c -o fuzz-lexer
