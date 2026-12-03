# Starting a local llama.cpp server

A small real server for the manual tests in [real_llamacpp_tests.md](real_llamacpp_tests.md). No GPU
needed; the model is a few hundred MB.

1. Install llama.cpp: a release archive from <https://github.com/ggml-org/llama.cpp/releases> or a
   package manager (`brew install llama.cpp`). Unpacking it under `.cache/` keeps it out of git.
2. Start the server (the first start downloads the model into `LLAMA_CACHE`):

   ```bash
   LLAMA_CACHE=.cache/models llama-server \
       -hf Qwen/Qwen2.5-0.5B-Instruct-GGUF:Q4_K_M \
       --port 8080 --ctx-size 8192 --parallel 4
   ```

   With an unpacked archive, use its path instead, e.g.
   `.cache/llama.cpp/llama-b12926/llama-server` (b12926 is the build these notes were written with).
3. Check that it is ready:

   ```bash
   curl -s http://localhost:8080/health     # {"status":"ok"}
   ```

`--parallel 4` means four requests run at once and the rest queue inside the server, so expect TTFT
to rise above `--concurrency 4`. `--ctx-size` is the total context to size for those four slots.
