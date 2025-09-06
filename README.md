# proc_top

## 概要

Linuxの/procから情報を取得し、  
- 最もCPUを使ったプロセス
- 最も物理メモリを使ったプロセス
- 最もディスクI/Oを行ったプロセス
- 最もネットワーク帯域を使ったプロセスを表示(nethogs(1)コマンドを実行するだけ)  
を表示する

## ビルド

```sh
cmake -S . -B build
cmake --build build/
```

## 実行

```sh
./build/proc_top
```

※ `nethogs` コマンドが必要です（`sudo apt install nethogs` など）。

## 出力例

```
[Max CPU] PID=1234 NAME="firefox" CPU%=150.23 (sample=1s, 8 cores basis)
[Max RSS] PID=5678 NAME="chrome" RSS=2048.00 MiB
[Max IO]  PID=4321 NAME="rsync"   IO=10240.00 KiB/s

[NetHogs output]
Adding local address: 192.168.11.4
Ethernet link detected

Refreshing:
unknown TCP/0/0 0       0

Refreshing:
curl/135447/1000        1.10078 113.876
unknown TCP/0/0 0       0
```