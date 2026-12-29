// Benchmark results for the landing page, written by bench/site_data.py from
// bench/results/. Only measured numbers go here.
//
// window.EPSILON_BENCH = { meta: {date, machine}, embedded: section, server: section }
// section: { method, engines: [{id, name, version}], metrics: [{id, label, better, unit}],
//            runs: [{valueBytes, keyBytes, records, results: {engine id: {metric id: number}}}] }

window.EPSILON_BENCH = {
  "meta": {
    "date": "2026-12-28",
    "machine": "Intel Core i5-11320H, NVMe SSD, Docker on Windows (WSL 2)"
  },
  "embedded": {
    "method": "Each engine linked into one C++ program. 256 MiB cache and 64 MiB log limit each, 4 CPUs, 3 repeats, median. Inserts, overwrites and reads use one thread; inserts and overwrites commit one record at a time without syncing. Durable writes use 16 threads; SQLite's figure has them combined into transactions by the application. Scans read 100 records. Amplification is from the inserts.",
    "engines": [
      {
        "id": "epsilondb",
        "name": "EpsilonDB",
        "version": "1.0.0"
      },
      {
        "id": "sqlite",
        "name": "SQLite",
        "version": "3.46.1"
      },
      {
        "id": "rocksdb",
        "name": "RocksDB",
        "version": "9.10.0"
      }
    ],
    "metrics": [
      {
        "id": "loadPerSec",
        "label": "Inserts, one per commit",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "overwritesPerSec",
        "label": "Overwrites",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "durablePerSec",
        "label": "Durable writes, 16 threads",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "readsPerSec",
        "label": "Point reads",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "missesPerSec",
        "label": "Reads of missing keys",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "rangeScansPerSec",
        "label": "Range scans",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "writeAmp",
        "label": "Write amplification",
        "better": "lower",
        "unit": "×"
      },
      {
        "id": "spaceAmp",
        "label": "Space amplification",
        "better": "lower",
        "unit": "×"
      }
    ],
    "runs": [
      {
        "valueBytes": 100,
        "keyBytes": 16,
        "records": 1000000,
        "results": {
          "epsilondb": {
            "loadPerSec": 194813.0,
            "overwritesPerSec": 183493.0,
            "durablePerSec": 8738.0,
            "readsPerSec": 440674.0,
            "missesPerSec": 473071.0,
            "rangeScansPerSec": 58824.0,
            "writeAmp": 4.94,
            "spaceAmp": 3.02
          },
          "sqlite": {
            "loadPerSec": 21947.0,
            "overwritesPerSec": 63832.0,
            "durablePerSec": 3758.0,
            "readsPerSec": 449760.0,
            "missesPerSec": 513270.0,
            "rangeScansPerSec": 40729.0,
            "writeAmp": 93.28,
            "spaceAmp": 1.21
          },
          "rocksdb": {
            "loadPerSec": 208003.0,
            "overwritesPerSec": 202641.0,
            "durablePerSec": 4436.0,
            "readsPerSec": 342205.0,
            "missesPerSec": 1499045.0,
            "rangeScansPerSec": 20638.0,
            "writeAmp": 2.19,
            "spaceAmp": 1.0
          }
        }
      },
      {
        "valueBytes": 1024,
        "keyBytes": 16,
        "records": 200000,
        "results": {
          "epsilondb": {
            "loadPerSec": 81960.0,
            "overwritesPerSec": 64222.0,
            "durablePerSec": 8379.0,
            "readsPerSec": 336523.0,
            "missesPerSec": 668043.0,
            "rangeScansPerSec": 16284.0,
            "writeAmp": 4.57,
            "spaceAmp": 2.71
          },
          "sqlite": {
            "loadPerSec": 7544.0,
            "overwritesPerSec": 19279.0,
            "durablePerSec": 3662.0,
            "readsPerSec": 336857.0,
            "missesPerSec": 433707.0,
            "rangeScansPerSec": 20287.0,
            "writeAmp": 41.08,
            "spaceAmp": 1.33
          },
          "rocksdb": {
            "loadPerSec": 159090.0,
            "overwritesPerSec": 172725.0,
            "durablePerSec": 4600.0,
            "readsPerSec": 327803.0,
            "missesPerSec": 2060467.0,
            "rangeScansPerSec": 11661.0,
            "writeAmp": 3.05,
            "spaceAmp": 1.01
          }
        }
      },
      {
        "valueBytes": 8192,
        "keyBytes": 16,
        "records": 30000,
        "results": {
          "epsilondb": {
            "loadPerSec": 19899.0,
            "overwritesPerSec": 23920.0,
            "durablePerSec": 6799.0,
            "readsPerSec": 175416.0,
            "missesPerSec": 2081697.0,
            "rangeScansPerSec": 3075.0,
            "writeAmp": 4.23,
            "spaceAmp": 2.52
          },
          "sqlite": {
            "loadPerSec": 4861.0,
            "overwritesPerSec": 8158.0,
            "durablePerSec": 3228.0,
            "readsPerSec": 49676.0,
            "missesPerSec": 55825.0,
            "rangeScansPerSec": 3257.0,
            "writeAmp": 4.23,
            "spaceAmp": 1.07
          },
          "rocksdb": {
            "loadPerSec": 51989.0,
            "overwritesPerSec": 61332.0,
            "durablePerSec": 3912.0,
            "readsPerSec": 241797.0,
            "missesPerSec": 2110908.0,
            "rangeScansPerSec": 3402.0,
            "writeAmp": 3.02,
            "spaceAmp": 1.01
          }
        }
      }
    ]
  },
  "server": {
    "method": "One server at a time in a container with 4 CPUs, 2 GB and a 256 MB cache; a Go client on the same Docker network; every acknowledged write on disk; 3 repeats, median. Scans (16 connections) return 100 records. Space is data files only, without logs. EpsilonDB and PostgreSQL with 100 B values are from a later run.",
    "engines": [
      {
        "id": "epsilondb",
        "name": "EpsilonDB",
        "version": "1.0.0"
      },
      {
        "id": "postgresql",
        "name": "PostgreSQL",
        "version": ""
      },
      {
        "id": "mysql",
        "name": "MySQL",
        "version": "8.4"
      },
      {
        "id": "mongodb",
        "name": "MongoDB",
        "version": "8"
      }
    ],
    "metrics": [
      {
        "id": "loadPerSec",
        "label": "Bulk load, records",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "reads1",
        "label": "Reads, 1 connection",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "reads16",
        "label": "Reads, 16 connections",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "reads64",
        "label": "Reads, 64 connections",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "rangeScansPerSec",
        "label": "Range scans",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "writes16",
        "label": "Durable writes, 16 connections",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "writes64",
        "label": "Durable writes, 64 connections",
        "better": "higher",
        "unit": "/s"
      },
      {
        "id": "writeAmp",
        "label": "Write amplification",
        "better": "lower",
        "unit": "×"
      },
      {
        "id": "spaceAmp",
        "label": "Space amplification",
        "better": "lower",
        "unit": "×"
      }
    ],
    "runs": [
      {
        "valueBytes": 100,
        "keyBytes": 16,
        "records": 1000000,
        "note": "PostgreSQL 19",
        "results": {
          "epsilondb": {
            "loadPerSec": 122361,
            "reads1": 13455,
            "reads16": 119192,
            "reads64": 176282,
            "rangeScansPerSec": 31245,
            "writes16": 8005,
            "writes64": 17524,
            "writeAmp": 5.51,
            "spaceAmp": 3.05
          },
          "postgresql": {
            "loadPerSec": 369193,
            "reads1": 9409,
            "reads16": 81125,
            "reads64": 72746,
            "rangeScansPerSec": 14962,
            "writes16": 8663,
            "writes64": 24590,
            "writeAmp": 8.41,
            "spaceAmp": 1.74
          },
          "mysql": {
            "loadPerSec": 207424,
            "reads1": 10917,
            "reads16": 75940,
            "reads64": 78457,
            "rangeScansPerSec": 24842,
            "writes16": 8436,
            "writes64": 21795,
            "writeAmp": 14.77,
            "spaceAmp": 2.17
          },
          "mongodb": {
            "loadPerSec": 245843,
            "reads1": 7395,
            "reads16": 46375,
            "reads64": 47723,
            "rangeScansPerSec": 2974,
            "writes16": 4814,
            "writes64": 10576,
            "writeAmp": 2.37,
            "spaceAmp": 1.21
          }
        }
      },
      {
        "valueBytes": 1024,
        "keyBytes": 16,
        "records": 200000,
        "note": "PostgreSQL 17",
        "results": {
          "epsilondb": {
            "loadPerSec": 48574,
            "reads1": 13541,
            "reads16": 119667,
            "reads64": 168037,
            "rangeScansPerSec": 11991,
            "writes16": 7327,
            "writes64": 13068,
            "writeAmp": 4.69,
            "spaceAmp": 2.7
          },
          "postgresql": {
            "loadPerSec": 136595,
            "reads1": 10070,
            "reads16": 83445,
            "reads64": 75496,
            "rangeScansPerSec": 9692,
            "writes16": 8289,
            "writes64": 20994,
            "writeAmp": 4.65,
            "spaceAmp": 1.18
          },
          "mysql": {
            "loadPerSec": 34703,
            "reads1": 7629,
            "reads16": 51205,
            "reads64": 47521,
            "rangeScansPerSec": 7107,
            "writes16": 4606,
            "writes64": 5343,
            "writeAmp": 11.97,
            "spaceAmp": 1.88
          },
          "mongodb": {
            "loadPerSec": 77156,
            "reads1": 7164,
            "reads16": 44616,
            "reads64": 44996,
            "rangeScansPerSec": 2936,
            "writes16": 3493,
            "writes64": 10194,
            "writeAmp": 2.1,
            "spaceAmp": 1.05
          }
        }
      }
    ]
  }
};
