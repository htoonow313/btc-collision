#!/bin/bash

# ================= 配置区域 =================

# 1. 定义输出文件名
OUTPUT_FILE="project_context.md"

# 2. 定义要排除的目录名称 (空格分隔)
# - build: 常见的构建目录
# - .git: git版本控制目录
# - .vscode / .idea: 编辑器配置
# - bin / lib: 二进制产物
EXCLUDE_DIRS=("build" "result" "cmake-build-debug" ".git" ".vscode" "bin" "lib" "running" "logs")

# 3. 【新增】定义要排除的特定文件或通配符 (空格分隔)
# - 支持直接文件名: "README.md"
# - 支持相对路径: "src/secret_config.js"
# - 支持通配符: "*.log" "*.tmp"
#EXCLUDE_FILES=("package-lock.json" "yarn.lock" "*.png" "src/ignored_file.txt")
EXCLUDE_FILES=("TODO.md" "nsys_easy" "full-opt-script-1.2.sh" "phase2_migration.sh")

# ===========================================

# 清空或创建输出文件
> "$OUTPUT_FILE"
SCRIPT_NAME=$(basename "$0")

echo "正在生成文档..."
echo "忽略目录: ${EXCLUDE_DIRS[*]}"
echo "忽略文件规则: ${EXCLUDE_FILES[*]}"

# 构建 find 命令的排除参数 (目录剪枝)
FIND_CMD="find . -type d \( "
FIRST=1
for dir in "${EXCLUDE_DIRS[@]}"; do
    if [ $FIRST -eq 0 ]; then
        FIND_CMD="$FIND_CMD -o "
    fi
    FIND_CMD="$FIND_CMD -name \"$dir\""
    FIRST=0
done
FIND_CMD="$FIND_CMD \) -prune -o -type f -print"

# 执行命令并处理文件
eval "$FIND_CMD" | sort | while read -r file; do

    # ---------------------------------------------------------
    # 核心修改逻辑开始
    # ---------------------------------------------------------

    # 1. 去掉路径开头的 "./"，方便匹配
    # 例如: "./src/main.c" -> "src/main.c"
    # 例如: "./README.md"  -> "README.md"
    rel_path="${file#./}"

    # 2. 强制排除: 输出文件本身 和 脚本本身
    if [[ "$rel_path" == "$OUTPUT_FILE" ]] || [[ "$rel_path" == "$SCRIPT_NAME" ]]; then
        continue
    fi

    # 3. 强制排除: 系统垃圾文件
    if [[ "$file" == *".DS_Store"* ]]; then
        continue
    fi

    # 4. 【新增】用户自定义文件排除逻辑
    # 标记是否需要跳过
    SHOULD_SKIP=0
    
    for ignore_pattern in "${EXCLUDE_FILES[@]}"; do
        # 使用 [[ $var == $pattern ]] 进行通配符匹配
        # 匹配成功则标记跳过，并退出内层循环
        if [[ "$rel_path" == $ignore_pattern ]]; then
            SHOULD_SKIP=1
            # 也可以在这里决定是否打印日志
            # echo "跳过文件 (匹配规则 $ignore_pattern): $file"
            break
        fi
    done

    # 如果标记为跳过，则执行 continue
    # 注意：continue 在 while 循环中生效
    if [ $SHOULD_SKIP -eq 1 ]; then
        continue
    fi

    # ---------------------------------------------------------
    # 核心修改逻辑结束
    # ---------------------------------------------------------

    echo "处理: $file"

    # 写入格式
    echo "$file" >> "$OUTPUT_FILE"
    echo '```' >> "$OUTPUT_FILE"
    cat "$file" >> "$OUTPUT_FILE"
    echo -e "\n\`\`\`\n" >> "$OUTPUT_FILE"

done

echo "------------------------------------------------"
echo "成功！文件已保存至: $OUTPUT_FILE"
