// `bench merge` turns the raw JSON lines of a run into one report with medians.
package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"slices"
)

type spread struct {
	Median float64 `json:"median"`
	Min    float64 `json:"min"`
	Max    float64 `json:"max"`
}

func summarize(values []float64) spread {
	sorted := slices.Sorted(slices.Values(values))
	n := len(sorted)
	return spread{(sorted[(n-1)/2] + sorted[n/2]) / 2, sorted[0], sorted[n-1]}
}

type disk struct {
	DB         string  `json:"db"`
	Size       string  `json:"size"`
	Repeat     int     `json:"repeat"`
	UserBytes  float64 `json:"user_bytes"`
	CgroupFrom float64 `json:"cgroup_wbytes_before"` // -1: not available
	CgroupTo   float64 `json:"cgroup_wbytes_after"`
	DeviceFrom float64 `json:"device_wbytes_before"` // every disk of the Docker VM
	DeviceTo   float64 `json:"device_wbytes_after"`
	DirFrom    float64 `json:"dir_bytes_before"` // allocated, logs included
	DirTo      float64 `json:"dir_bytes_after"`
	DataBytes  float64 `json:"data_bytes"` // table and index only
}

type result struct {
	DB          string `json:"db"`
	Size        string `json:"size"`
	Workload    string `json:"workload"`
	Concurrency int    `json:"concurrency"`
	Repeats     int    `json:"repeats"`
	Throughput  spread `json:"ops_per_sec"`
	P50         spread `json:"p50_ms"`
	P99         spread `json:"p99_ms"`
}

type diskResult struct {
	DB      string            `json:"db"`
	Size    string            `json:"size"`
	Repeats int               `json:"repeats"`
	Metrics map[string]spread `json:"metrics"`
}

func merge(in io.Reader, out io.Writer) error {
	var metadata []json.RawMessage
	var raw []json.RawMessage
	var errorLines []json.RawMessage
	var resultKeys, diskKeys []string
	measurements := map[string][]measurement{}
	disks := map[string][]disk{}
	peaks := map[string][]float64{}

	lines := bufio.NewScanner(in)
	lines.Buffer(make([]byte, 1<<20), 1<<20)
	for lines.Scan() {
		if len(lines.Bytes()) == 0 {
			continue
		}
		line := json.RawMessage(slices.Clone(lines.Bytes()))
		var head struct{ Type string }
		if err := json.Unmarshal(line, &head); err != nil {
			return fmt.Errorf("bad line %q: %w", line, err)
		}
		raw = append(raw, line)
		switch head.Type {
		case "measure":
			var m measurement
			if err := json.Unmarshal(line, &m); err != nil {
				return err
			}
			key := fmt.Sprintf("%s|%s|%s|%d", m.Size, m.Workload, m.DB, m.Concurrency)
			if measurements[key] == nil {
				resultKeys = append(resultKeys, key)
			}
			measurements[key] = append(measurements[key], m)
		case "disk":
			var d disk
			if err := json.Unmarshal(line, &d); err != nil {
				return err
			}
			key := d.Size + "|" + d.DB
			if disks[key] == nil {
				diskKeys = append(diskKeys, key)
			}
			disks[key] = append(disks[key], d)
		case "memory":
			var m struct {
				DB, Size string
				Peak     float64 `json:"cgroup_peak_bytes"`
			}
			if err := json.Unmarshal(line, &m); err != nil {
				return err
			}
			if m.Peak >= 0 {
				peaks[m.Size+"|"+m.DB] = append(peaks[m.Size+"|"+m.DB], m.Peak)
			}
		case "error":
			errorLines = append(errorLines, line)
		default:
			metadata = append(metadata, line)
		}
	}
	if err := lines.Err(); err != nil {
		return err
	}

	var results []result
	for _, key := range resultKeys {
		group := measurements[key]
		var throughput, p50, p99 []float64
		for _, m := range group {
			throughput, p50, p99 = append(throughput, m.Throughput), append(p50, m.P50), append(p99, m.P99)
		}
		first := group[0]
		results = append(results, result{first.DB, first.Size, first.Workload, first.Concurrency, len(group),
			summarize(throughput), summarize(p50), summarize(p99)})
	}

	var diskResults []diskResult
	for _, key := range diskKeys {
		group := disks[key]
		values := map[string][]float64{}
		for _, d := range group {
			add := func(name string, value float64) { values[name] = append(values[name], value/d.UserBytes) }
			if d.CgroupFrom >= 0 && d.CgroupTo >= 0 {
				add("write_amp_cgroup", d.CgroupTo-d.CgroupFrom)
			}
			add("write_amp_vm_disks", d.DeviceTo-d.DeviceFrom)
			add("space_amp_data", d.DataBytes)
			add("space_amp_directory", d.DirTo)
			add("space_amp_directory_growth", d.DirTo-d.DirFrom)
		}
		metrics := map[string]spread{}
		for name, v := range values {
			metrics[name] = summarize(v)
		}
		if len(peaks[key]) > 0 {
			metrics["memory_peak_bytes"] = summarize(peaks[key])
		}
		diskResults = append(diskResults, diskResult{group[0].DB, group[0].Size, len(group), metrics})
	}

	table(os.Stderr, results, diskResults)
	encoder := json.NewEncoder(out)
	encoder.SetIndent("", "  ")
	return encoder.Encode(map[string]any{
		"metadata": metadata,
		"results":  results,
		"disk":     diskResults,
		"errors":   errorLines,
		"raw":      raw,
	})
}

func table(out io.Writer, results []result, disks []diskResult) {
	fmt.Fprintf(out, "\n%-7s %-12s %-10s %4s %12s %10s %10s\n", "size", "workload", "db", "c", "ops/s", "p50 ms", "p99 ms")
	sorted := slices.Clone(results)
	slices.SortStableFunc(sorted, func(a, b result) int {
		return slices.Compare([]string{a.Size, a.Workload, fmt.Sprintf("%04d", a.Concurrency)},
			[]string{b.Size, b.Workload, fmt.Sprintf("%04d", b.Concurrency)})
	})
	for _, r := range sorted {
		fmt.Fprintf(out, "%-7s %-12s %-10s %4d %12.0f %10.3f %10.3f\n",
			r.Size, r.Workload, r.DB, r.Concurrency, r.Throughput.Median, r.P50.Median, r.P99.Median)
	}
	fmt.Fprintf(out, "\n%-7s %-10s %14s %14s %14s %14s\n", "size", "db", "write amp", "(VM disks)", "space: data", "space: dir")
	for _, d := range disks {
		fmt.Fprintf(out, "%-7s %-10s %14.2f %14.2f %14.2f %14.2f\n", d.Size, d.DB, d.Metrics["write_amp_cgroup"].Median,
			d.Metrics["write_amp_vm_disks"].Median, d.Metrics["space_amp_data"].Median, d.Metrics["space_amp_directory"].Median)
	}
}
