// Experiment 1: memory after fork().
#include <cstdio>
#include <sys/wait.h>
#include <unistd.h>

int global_value = 42;

int main() {
    int stack_value = 7;
    int* heap_value = new int(100);

    std::printf("before fork : global=%d stack=%d heap=%d\n", global_value, stack_value, *heap_value);
    std::printf("addresses   : global=%p stack=%p heap=%p\n", static_cast<void*>(&global_value),
                static_cast<void*>(&stack_value), static_cast<void*>(heap_value));
    std::fflush(stdout);

    pid_t pid = fork();
    if (pid < 0) { std::perror("fork"); return 2; }
    if (pid == 0) {
        global_value = 99;
        stack_value = 77;
        *heap_value = 1000;
        std::printf("child       : global=%d stack=%d heap=%d  (same addresses: %p %p %p)\n", global_value,
                    stack_value, *heap_value, static_cast<void*>(&global_value),
                    static_cast<void*>(&stack_value), static_cast<void*>(heap_value));
        std::fflush(stdout);
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    std::printf("parent after: global=%d stack=%d heap=%d\n", global_value, stack_value, *heap_value);

    bool unchanged = global_value == 42 && stack_value == 7 && *heap_value == 100;
    std::printf("RESULT: %s\n", unchanged ? "parent memory unchanged (separate copies)": "parent memory CHANGED (unexpected)");
    delete heap_value;
    return unchanged ? 0 : 1;
}
