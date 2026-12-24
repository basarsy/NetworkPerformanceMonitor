# Records docs/demo.gif with VHS (https://github.com/charmbracelet/vhs). Needs tmux.
# Run from the repository root after building: vhs docs/demo.tape
Output docs/demo.gif
Set Shell bash
Set FontSize 15
Set Width 1500
Set Height 860
Set Padding 12
Set TypingSpeed 35ms
Set Framerate 15
Env LC_ALL "C.UTF-8"

Hide
Type "cd network_monitor && export PS1='$ ' && tmux -u -f /dev/null new-session -d -s demo \; set -g status off \; set -g pane-border-style fg=colour240 \; set -g pane-active-border-style fg=colour240 \; split-window -h \; select-pane -L && tmux -u attach -t demo" Enter
Sleep 1s
Type "PS1='server$ '; clear" Enter
Ctrl+B
Type "o"
Type "PS1='client$ '; clear" Enter
Ctrl+B
Type "o"
Sleep 500ms
Show

Type "./netserver --snr 8" Enter
Sleep 1500ms
Ctrl+B
Type "o"
Type "./netmonitor --connect localhost --server-ping --count 5" Enter
Sleep 2500ms
Type "clear; ./netmonitor --connect localhost --send test.png" Enter
Sleep 4s
Type "clear; ./netmonitor --connect localhost --server-stats" Enter
Sleep 4s
