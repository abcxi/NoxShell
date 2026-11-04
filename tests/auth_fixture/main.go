// This fixture only listens on loopback and uses an ephemeral host key and a
// fixed synthetic password. It never reads the user's SSH or app credentials.
package main

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/ssh"
)

const syntheticPassword = "noxshell-integration-test-only"
const syntheticUnicodePassword = "  SSH。密码é！'\u00a0🔑 $();  "

var outputMutex sync.Mutex

func report(event string, fields map[string]any) {
	if fields == nil {
		fields = map[string]any{}
	}
	fields["event"] = event
	outputMutex.Lock()
	defer outputMutex.Unlock()
	_ = json.NewEncoder(os.Stdout).Encode(fields)
}

func main() {
	method := flag.String("auth", "password", "password, interactive, or both")
	passwordCase := flag.String("password-case", "ascii", "fixed synthetic password: ascii or unicode")
	noneDelay := flag.Int("none-delay-ms", 0, "delay the first authentication response")
	passwordDelay := flag.Int("password-delay-ms", 0, "delay a password response")
	rejectPassword := flag.Bool("reject-password", false, "reject ordinary password but permit interactive fallback")
	hostKey := flag.String("host-key", "ed25519", "ed25519, ecdsa, rsa256, or rsa512")
	kex := flag.String("kex", "", "restrict the key exchange algorithm")
	cipher := flag.String("cipher", "", "restrict the encryption algorithm")
	rekeyBytes := flag.Uint64("rekey-bytes", 0, "rekey after this many bytes")
	shellMode := flag.String("shell-mode", "prompt", "prompt, echo, no-read, flood, burst, burst-close, or reset")
	metricsMode := flag.String("metrics-mode", "off", "off, normal, or oversized (synthetic data, never execute commands)")
	sizeMode := flag.String("directory-size-mode", "off", "off, normal, error, oversized, or mixed (synthetic data only)")
	channelDelay := flag.Int("extra-channel-delay-ms", 0, "delay additional channel opens")
	sftpRoot := flag.String("sftp-root", "", "optional absolute temporary directory for real local OpenSSH SFTP tests")
	sftpDenyMetadata := flag.Bool("sftp-deny-metadata", false, "deny fsetstat for fail-closed metadata tests")
	flag.Parse()
	if *sftpRoot != "" && !filepath.IsAbs(*sftpRoot) {
		panic("sftp-root must be absolute")
	}
	expectedPassword := syntheticPassword
	if *passwordCase == "unicode" {
		expectedPassword = syntheticUnicodePassword
	} else if *passwordCase != "ascii" {
		panic("unsupported synthetic password case")
	}

	var privateKey any
	var err error
	switch *hostKey {
	case "ed25519":
		_, privateKey, err = ed25519.GenerateKey(rand.Reader)
	case "ecdsa":
		privateKey, err = ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	case "rsa256", "rsa512":
		privateKey, err = rsa.GenerateKey(rand.Reader, 2048)
	default:
		panic("unsupported fixture host key")
	}
	if err != nil {
		panic(err)
	}
	signer, err := ssh.NewSignerFromKey(privateKey)
	if err != nil {
		panic(err)
	}
	if *hostKey == "rsa256" || *hostKey == "rsa512" {
		algorithm := ssh.KeyAlgoRSASHA256
		if *hostKey == "rsa512" {
			algorithm = ssh.KeyAlgoRSASHA512
		}
		signer, err = ssh.NewSignerWithAlgorithms(signer.(ssh.AlgorithmSigner), []string{algorithm})
		if err != nil {
			panic(err)
		}
	}
	config := &ssh.ServerConfig{
		BannerCallback: func(c ssh.ConnMetadata) string {
			report("discovery_started", nil)
			time.Sleep(time.Duration(*noneDelay) * time.Millisecond)
			return "NoxShell local synthetic authentication fixture\n"
		},
		AuthLogCallback: func(c ssh.ConnMetadata, authMethod string, err error) {
			report("auth_result", map[string]any{"method": authMethod, "success": err == nil})
		},
	}
	if *kex != "" {
		config.KeyExchanges = []string{*kex}
	}
	if *cipher != "" {
		config.Ciphers = []string{*cipher}
	}
	config.RekeyThreshold = *rekeyBytes
	if *method == "password" || *method == "both" {
		config.PasswordCallback = func(c ssh.ConnMetadata, password []byte) (*ssh.Permissions, error) {
			report("method_started", map[string]any{"method": "password"})
			time.Sleep(time.Duration(*passwordDelay) * time.Millisecond)
			if !*rejectPassword && c.User() == "fixture-user" && string(password) == expectedPassword {
				return nil, nil
			}
			return nil, errors.New("synthetic credential rejected")
		}
	}
	if *method == "interactive" || *method == "both" {
		config.KeyboardInteractiveCallback = func(c ssh.ConnMetadata, challenge ssh.KeyboardInteractiveChallenge) (*ssh.Permissions, error) {
			report("method_started", map[string]any{"method": "keyboard-interactive"})
			answers, err := challenge("fixture", "", []string{"Password:"}, []bool{false})
			if err != nil {
				return nil, err
			}
			if c.User() == "fixture-user" && len(answers) == 1 && answers[0] == expectedPassword {
				return nil, nil
			}
			return nil, errors.New("synthetic credential rejected")
		}
	}
	config.AddHostKey(signer)
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer listener.Close()
	report("listening", map[string]any{"port": listener.Addr().(*net.TCPAddr).Port, "fingerprint": ssh.FingerprintSHA256(signer.PublicKey())})
	conn, err := listener.Accept()
	if err != nil {
		panic(err)
	}
	defer conn.Close()
	server, channels, requests, err := ssh.NewServerConn(conn, config)
	if err != nil {
		report("connection_closed", nil)
		return
	}
	defer server.Close()
	report("authenticated", nil)
	go ssh.DiscardRequests(requests)
	channelCount := 0
	for incoming := range channels {
		if incoming.ChannelType() != "session" {
			_ = incoming.Reject(ssh.UnknownChannelType, "fixture only supports a shell")
			continue
		}
		if channelCount > 0 {
			time.Sleep(time.Duration(*channelDelay) * time.Millisecond)
		}
		channelCount++
		channel, channelRequests, err := incoming.Accept()
		if err != nil {
			continue
		}
		go func() {
			defer channel.Close()
			inputDone := make(chan struct{})
			if *shellMode != "no-read" && *sftpRoot == "" {
				go func() {
					defer close(inputDone)
					var target io.Writer = io.Discard
					if *shellMode == "echo" {
						target = channel
					}
					_, _ = io.Copy(target, channel)
				}()
			}
			for request := range channelRequests {
				supported := request.Type == "pty-req" || request.Type == "shell" || request.Type == "window-change" ||
					(request.Type == "subsystem" && *sftpRoot != "") ||
					(request.Type == "exec" && (*metricsMode != "off" || *sizeMode != "off"))
				if request.WantReply {
					_ = request.Reply(supported, nil)
				}
				if request.Type == "subsystem" && *sftpRoot != "" {
					var payload struct{ Name string }
					if ssh.Unmarshal(request.Payload, &payload) != nil || payload.Name != "sftp" {
						return
					}
					serverPath := ""
					for _, candidate := range []string{"/usr/libexec/sftp-server", "/usr/lib/openssh/sftp-server", "/usr/lib/ssh/sftp-server"} {
						if info, err := os.Stat(candidate); err == nil && info.Mode().IsRegular() {
							serverPath = candidate
							break
						}
					}
					if serverPath == "" {
						return
					}
					ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
					defer cancel()
					args := []string{"-d", *sftpRoot, "-u", "077"}
					if *sftpDenyMetadata {
						args = append(args, "-P", "fsetstat")
					}
					cmd := exec.CommandContext(ctx, serverPath, args...)
					cmd.Stdin, cmd.Stdout, cmd.Stderr = channel, channel, io.Discard
					cmd.WaitDelay = time.Second
					_ = cmd.Run()
					return
				}
				if request.Type == "exec" && *sizeMode != "off" {
					var payload struct{ Command string }
					if err := ssh.Unmarshal(request.Payload, &payload); err != nil {
						return
					}
					if strings.Contains(payload.Command, "NOXSHELL_SERVER_TOOLS_V1") {
						report("tool_started", nil)
						var status uint32
						if strings.Contains(payload.Command, "TOOL_WAIT") {
							<-inputDone
							report("tool_stopped", nil)
							status = 130
						} else if *sizeMode == "oversized" {
							_, _ = channel.Write(bytes.Repeat([]byte("x"), 300*1024))
						} else if *sizeMode == "error" {
							_, _ = io.WriteString(channel.Stderr(), "python3: unavailable\n")
							status = 127
						} else {
							_, _ = io.WriteString(channel, "{\"rows\":[{\"ip\":\"198.51.100.2\",\"connections\":200}]}\n")
						}
						_, _ = channel.SendRequest("exit-status", false, ssh.Marshal(struct{ Status uint32 }{status}))
						return
					}
					if strings.Contains(payload.Command, "NOXSHELL_DIRECTORY_SIZE_V1") {
						waiting := *sizeMode == "mixed" && strings.Contains(payload.Command, "p='/wait'")
						report("size_started", map[string]any{"waiting": waiting})
						var status uint32
						if waiting {
							<-inputDone
							report("size_stopped", nil)
							status = 130
						} else if *sizeMode == "error" {
							_, _ = io.WriteString(channel, "42\t/synthetic-partial\n")
							_, _ = io.WriteString(channel.Stderr(), "Permission denied\n")
							status = 1
						} else if *sizeMode == "oversized" {
							_, _ = channel.Write(bytes.Repeat([]byte("x"), 100*1024))
						} else {
							_, _ = io.WriteString(channel, "42\t/synthetic\n")
						}
						_, _ = channel.SendRequest("exit-status", false, ssh.Marshal(struct{ Status uint32 }{status}))
						return
					}
				}
				if request.Type == "exec" && *metricsMode != "off" {
					var payload struct{ Command string }
					if err := ssh.Unmarshal(request.Payload, &payload); err != nil {
						return
					}
					processes := strings.Contains(payload.Command, "ps -eo")
					disks := strings.Contains(payload.Command, "df -Pkl")
					report("metrics_requested", map[string]any{"processes": processes, "disks": disks})
					if *metricsMode == "oversized" {
						_, _ = channel.Write(bytes.Repeat([]byte("x"), 600*1024))
					} else {
						_, _ = io.WriteString(channel, "__CPU__\ncpu 10 0 2 50 0 0 0 0\ncpu0 10 0 2 50 0 0 0 0\n__MEM__\nMemTotal: 1024 kB\nMemAvailable: 512 kB\n__LOAD__\n0.1 0.2 0.3 1/10 22\n__UPTIME__\n42 30\n__NET__\n")
						if processes {
							_, _ = io.WriteString(channel, "__PROC__\n42 test 1.0 2.0 10 sh\n")
						}
						if disks {
							_, _ = io.WriteString(channel, "__DISK__\n/dev/test 100 20 80 20% /\n")
						}
					}
					_, _ = channel.SendRequest("exit-status", false, ssh.Marshal(struct{ Status uint32 }{0}))
					return
				}
				if request.Type == "shell" {
					if *sftpRoot != "" {
						go func() { defer close(inputDone); _, _ = io.Copy(io.Discard, channel) }()
					}
					report("shell_opened", nil)
					_, _ = channel.Write([]byte("fixture-user@localtest:~$ "))
					switch *shellMode {
					case "reset":
						time.Sleep(100 * time.Millisecond)
						_ = conn.(*net.TCPConn).SetLinger(0)
						_ = conn.Close()
						return
					case "burst", "burst-close":
						_, _ = channel.Write(bytes.Repeat([]byte("x"), 1024*1024))
						_, _ = channel.Stderr().Write([]byte("stderr-tail-marker\n"))
						if *shellMode == "burst-close" {
							_ = channel.Close()
							_ = conn.Close()
						}
						return
					case "flood":
						go func() { _, _ = channel.Stderr().Write([]byte("stderr-fairness-marker\n")) }()
						chunk := bytes.Repeat([]byte("x"), 32*1024)
						deadline := time.Now().Add(3 * time.Second)
						for time.Now().Before(deadline) {
							if _, err := channel.Write(chunk); err != nil {
								return
							}
						}
					}
				}
			}
		}()
	}
}
