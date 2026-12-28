// The benchmark client. run.sh calls it once per step; results are JSON lines on
// stdout and progress goes to stderr.
package main

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"flag"
	"fmt"
	"hash/crc32"
	"math"
	"math/rand/v2"
	"os"
	"slices"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

const keyBytes = 16

func keyOf(n int) string { return fmt.Sprintf("k%015d", n) }

// Random bytes, so that no server can compress its way to a better result.
func fill(random *rand.PCG, value []byte) {
	var word [8]byte
	for i := 0; i < len(value); i += 8 {
		binary.LittleEndian.PutUint64(word[:], random.Uint64())
		copy(value[i:], word[:])
	}
}

type config struct {
	db, addr, size, order                  string
	repeat, records, valueSize             int
	batch, loaders, scanLength             int
	readConc, writeConc, scanConc, mixConc string
	duration, warmup, timeout              time.Duration
}

type measurement struct {
	Type        string  `json:"type"`
	DB          string  `json:"db"`
	Size        string  `json:"size"`
	Repeat      int     `json:"repeat"`
	Workload    string  `json:"workload"`
	Concurrency int     `json:"concurrency"`
	Ops         int     `json:"ops"` // records for load, requests otherwise
	Seconds     float64 `json:"seconds"`
	Throughput  float64 `json:"ops_per_sec"`
	P50         float64 `json:"p50_ms"` // per request; a load request is one batch
	P99         float64 `json:"p99_ms"`
}

func emit(value any) {
	line, err := json.Marshal(value)
	if err != nil {
		fail(err)
	}
	fmt.Println(string(line))
}

func fail(err error) {
	fmt.Fprintln(os.Stderr, "bench:", err)
	os.Exit(1)
}

// Nearest-rank percentile of sorted latencies, in milliseconds.
func percentile(sorted []time.Duration, p float64) float64 {
	if len(sorted) == 0 {
		return 0
	}
	rank := max(int(math.Ceil(p*float64(len(sorted)))), 1)
	return float64(sorted[rank-1].Microseconds()) / 1000
}

func report(c *config, workload string, concurrency, ops int, elapsed time.Duration, latencies []time.Duration) {
	slices.Sort(latencies)
	m := measurement{"measure", c.db, c.size, c.repeat, workload, concurrency, ops, elapsed.Seconds(),
		float64(ops) / elapsed.Seconds(), percentile(latencies, 0.50), percentile(latencies, 0.99)}
	emit(m)
	fmt.Fprintf(os.Stderr, "  %-9s %-6s %-11s c=%-3d %10.0f ops/s  p50 %8.3f ms  p99 %8.3f ms\n",
		c.db, c.size, workload, concurrency, m.Throughput, m.P50, m.P99)
}

func connect(ctx context.Context, database Database, count int) []Conn {
	conns := make([]Conn, count)
	for i := range conns {
		conn, err := database.Connect(ctx)
		if err != nil {
			fail(fmt.Errorf("connection %d of %d: %w", i+1, count, err))
		}
		conns[i] = conn
	}
	return conns
}

// Inserts every record once, in batches spread over a few connections.
func load(ctx context.Context, c *config, database Database) {
	order := make([]int, c.records)
	for i := range order {
		order[i] = i
	}
	if c.order == "random" {
		// The same order for every database.
		shuffle := rand.New(rand.NewPCG(42, uint64(c.repeat)))
		shuffle.Shuffle(len(order), func(i, j int) { order[i], order[j] = order[j], order[i] })
	}

	conns := connect(ctx, database, c.loaders)
	latencies := make([][]time.Duration, c.loaders)
	var next atomic.Int64
	var group sync.WaitGroup
	start := time.Now()
	for w, conn := range conns {
		group.Add(1)
		go func() {
			defer group.Done()
			random := rand.NewPCG(7, uint64(w))
			keys := make([]string, 0, c.batch)
			values := make([][]byte, c.batch)
			for i := range values {
				values[i] = make([]byte, c.valueSize)
			}
			for {
				from := int(next.Add(int64(c.batch))) - c.batch
				if from >= c.records {
					return
				}
				keys = keys[:0]
				for i, n := range order[from:min(from+c.batch, c.records)] {
					keys = append(keys, keyOf(n))
					fill(random, values[i])
				}
				sent := time.Now()
				if err := conn.BulkInsert(ctx, keys, values[:len(keys)]); err != nil {
					fail(fmt.Errorf("load: %w", err))
				}
				latencies[w] = append(latencies[w], time.Since(sent))
			}
		}()
	}
	group.Wait()
	elapsed := time.Since(start)
	for _, conn := range conns {
		conn.Close()
	}
	report(c, "load", c.loaders, c.records, elapsed, slices.Concat(latencies...))
}

type operation int

const (
	read operation = iota
	write
	scan
)

// Runs one workload closed-loop: each worker sends its next request when the last
// one is answered. Requests that start during the warm-up are not counted.
func measure(ctx context.Context, c *config, database Database, workload string, concurrency int) {
	conns := connect(ctx, database, concurrency)
	latencies := make([][2][]time.Duration, concurrency) // reads and scans, writes
	finished := make([]time.Time, concurrency)
	var group sync.WaitGroup
	measureFrom := time.Now().Add(c.warmup)
	until := measureFrom.Add(c.duration)

	for w, conn := range conns {
		group.Add(1)
		go func() {
			defer group.Done()
			// Each repeat, workload, concurrency and worker has its own sequence.
			stream := uint64(crc32.ChecksumIEEE([]byte(workload)))<<32 | uint64(concurrency)<<16 | uint64(w)
			source := rand.NewPCG(uint64(c.repeat), stream)
			random := rand.New(source)
			value := make([]byte, c.valueSize)
			for {
				kind := read
				switch {
				case workload == "write" || workload == "mixed" && random.IntN(2) == 0:
					kind = write
					fill(source, value)
				case workload == "scan":
					kind = scan
				}

				sent := time.Now()
				if !sent.Before(until) {
					return
				}
				var err error
				switch kind {
				case read:
					var size int
					size, err = conn.Get(ctx, keyOf(random.IntN(c.records)))
					if err == nil && size != c.valueSize {
						err = fmt.Errorf("value has %d bytes, want %d", size, c.valueSize)
					}
				case write:
					err = conn.Update(ctx, keyOf(random.IntN(c.records)), value)
				case scan:
					from := random.IntN(c.records - c.scanLength + 1)
					var rows, size int
					rows, size, err = conn.Scan(ctx, keyOf(from), keyOf(from+c.scanLength), c.scanLength)
					if err == nil && (rows != c.scanLength || size != rows*c.valueSize) {
						err = fmt.Errorf("scan from %d returned %d rows and %d bytes", from, rows, size)
					}
				}
				if err != nil {
					fail(fmt.Errorf("%s: %w", workload, err))
				}
				done := time.Now()
				if !sent.Before(measureFrom) {
					half := 0
					if kind == write {
						half = 1
					}
					latencies[w][half] = append(latencies[w][half], done.Sub(sent))
					finished[w] = done
				}
			}
		}()
	}
	group.Wait()
	for _, conn := range conns {
		conn.Close()
	}

	last := slices.MaxFunc(finished, time.Time.Compare)
	elapsed := last.Sub(measureFrom)
	var reads, writes, all []time.Duration
	for _, l := range latencies {
		reads = append(reads, l[0]...)
		writes = append(writes, l[1]...)
	}
	all = append(append(all, reads...), writes...)
	if len(all) == 0 {
		fail(fmt.Errorf("%s: no request started and finished in the measured time", workload))
	}
	report(c, workload, concurrency, len(all), elapsed, all)
	if workload == "mixed" {
		report(c, "mixed-read", concurrency, len(reads), elapsed, reads)
		report(c, "mixed-write", concurrency, len(writes), elapsed, writes)
	}
}

func levels(list string) []int {
	var result []int
	for _, word := range strings.Fields(strings.ReplaceAll(list, ",", " ")) {
		n, err := strconv.Atoi(word)
		if err != nil || n < 1 {
			fail(fmt.Errorf("bad concurrency %q", word))
		}
		result = append(result, n)
	}
	return result
}

func main() {
	if len(os.Args) < 2 {
		fail(fmt.Errorf("usage: bench wait|setup|version|load|checkpoint|settle|datasize|run|merge [flags]"))
	}
	command := os.Args[1]
	if command == "merge" {
		if err := merge(os.Stdin, os.Stdout); err != nil {
			fail(err)
		}
		return
	}

	var c config
	flags := flag.NewFlagSet(command, flag.ExitOnError)
	flags.StringVar(&c.db, "db", "", "epsilondb, postgres, mysql or mongodb")
	flags.StringVar(&c.addr, "addr", "", "host:port of the server")
	flags.StringVar(&c.size, "size", "small", "label of the value size")
	flags.IntVar(&c.repeat, "repeat", 1, "number of this repeat")
	flags.IntVar(&c.records, "records", 100000, "records in the table")
	flags.IntVar(&c.valueSize, "value-size", 100, "bytes per value")
	flags.StringVar(&c.order, "order", "random", "load order: random or sequential keys")
	flags.IntVar(&c.batch, "batch", 1000, "records per bulk request")
	flags.IntVar(&c.loaders, "loaders", 4, "connections that load")
	flags.IntVar(&c.scanLength, "scan-length", 100, "keys per range scan")
	flags.StringVar(&c.readConc, "read-concurrency", "1,16,64", "")
	flags.StringVar(&c.scanConc, "scan-concurrency", "16", "")
	flags.StringVar(&c.mixConc, "mixed-concurrency", "16", "")
	flags.StringVar(&c.writeConc, "write-concurrency", "1,16,64", "")
	flags.DurationVar(&c.duration, "duration", 10*time.Second, "measured time per workload")
	flags.DurationVar(&c.warmup, "warmup", 2*time.Second, "unmeasured time before it")
	flags.DurationVar(&c.timeout, "timeout", 3*time.Minute, "how long wait waits")
	flags.Parse(os.Args[2:])

	maxConns := c.loaders
	for _, list := range []string{c.readConc, c.writeConc, c.scanConc, c.mixConc} {
		maxConns = max(maxConns, slices.Max(append(levels(list), 1)))
	}
	database, err := openDatabase(c.db, c.addr, maxConns)
	if err != nil {
		fail(err)
	}
	ctx := context.Background()

	switch command {
	case "wait":
		deadline := time.Now().Add(c.timeout)
		for {
			attempt, cancel := context.WithTimeout(ctx, 5*time.Second)
			err := database.Ping(attempt)
			cancel()
			if err == nil {
				return
			}
			if time.Now().After(deadline) {
				fail(fmt.Errorf("server did not come up: %w", err))
			}
			time.Sleep(time.Second)
		}
	case "setup":
		err = database.Setup(ctx)
	case "version":
		var version string
		if version, err = database.Version(ctx); err == nil {
			fmt.Println(version)
		}
	case "checkpoint":
		err = database.Checkpoint(ctx)
	case "settle":
		err = database.Settle(ctx)
	case "datasize":
		var size int64
		if size, err = database.DataBytes(ctx); err == nil {
			fmt.Println(size)
		}
	case "load":
		load(ctx, &c, database)
	case "run":
		if c.records < c.scanLength {
			fail(fmt.Errorf("need at least %d records", c.scanLength))
		}
		// Reads come first, on the freshly loaded table; writes change its layout.
		for _, w := range []struct{ name, levels string }{
			{"read", c.readConc}, {"scan", c.scanConc}, {"mixed", c.mixConc}, {"write", c.writeConc},
		} {
			for _, n := range levels(w.levels) {
				measure(ctx, &c, database, w.name, n)
			}
		}
	default:
		err = fmt.Errorf("unknown command %q", command)
	}
	if err != nil {
		fail(err)
	}
}
