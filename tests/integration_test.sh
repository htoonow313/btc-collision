#!/bin/bash

BIN="./build/bin/btc_miner"
CONFIG="config.example.toml"

if [ ! -f "$BIN" ]; then
    echo "Binary not found!"
    exit 1
fi

echo "[Test] 1. Benchmark Mode Start & Stop"
# 启动后台进程
$BIN --config $CONFIG --bench > miner_test.log 2>&1 &
PID=$!

echo "Miner PID: $PID. Waiting 5 seconds for warm up..."
sleep 5

# 检查进程是否还在
if ps -p $PID > /dev/null; then
    echo "Miner is running. Sending SIGINT..."
    kill -SIGINT $PID
    
    # 等待退出
    wait $PID
    EXIT_CODE=$?
    
    if [ $EXIT_CODE -eq 0 ]; then
        echo "Miner exited successfully."
    else
        echo "Miner exited with error code: $EXIT_CODE"
        tail -n 20 miner_test.log
        exit 1
    fi
else
    echo "Miner crashed early!"
    tail -n 20 miner_test.log
    exit 1
fi

# 检查日志关键字
if grep -q "GPU Worker started" miner_test.log && grep -q "Stopping pipeline" miner_test.log; then
    echo "[PASS] Benchmark run log verified."
else
    echo "[FAIL] Logs missing expected keywords."
    exit 1
fi

echo "All Integration Tests Passed."
rm miner_test.log