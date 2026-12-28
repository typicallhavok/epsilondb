// One Database per server under test. Every worker gets its own Conn, and every
// statement on the SQL databases is prepared and goes through the primary key.
package main

import (
	"context"
	"database/sql"
	"errors"
	"fmt"
	"strconv"
	"strings"
	"time"

	"github.com/go-sql-driver/mysql"
	"github.com/jackc/pgx/v5"
	"github.com/redis/go-redis/v9"
	"go.mongodb.org/mongo-driver/v2/bson"
	"go.mongodb.org/mongo-driver/v2/mongo"
	"go.mongodb.org/mongo-driver/v2/mongo/options"
	"go.mongodb.org/mongo-driver/v2/mongo/writeconcern"
)

const password = "epsbench"

// Conn is one client connection. A write has been acknowledged as durable when the
// call returns.
type Conn interface {
	// BulkInsert stores a batch of new records with one request.
	BulkInsert(ctx context.Context, keys []string, values [][]byte) error
	// Update overwrites the value of an existing key.
	Update(ctx context.Context, key string, value []byte) error
	// Get returns the size of the value of an existing key.
	Get(ctx context.Context, key string) (int, error)
	// Scan reads the records with start <= key < end, at most limit of them, in
	// key order, and returns how many came back and their value bytes.
	Scan(ctx context.Context, start, end string, limit int) (rows, valueBytes int, err error)
	Close()
}

// Database is the administrative side of a server.
type Database interface {
	Ping(ctx context.Context) error
	Setup(ctx context.Context) error // creates the empty table
	Connect(ctx context.Context) (Conn, error)
	Version(ctx context.Context) (string, error)
	// Checkpoint pushes everything still only in the log or in memory into the data files.
	Checkpoint(ctx context.Context) error
	// Settle is the usual housekeeping after a bulk load, then a checkpoint.
	Settle(ctx context.Context) error
	// DataBytes is the size of the table and its index, without logs. -1 means the
	// runner has to measure the data file itself.
	DataBytes(ctx context.Context) (int64, error)
}

func openDatabase(name, addr string, maxConns int) (Database, error) {
	switch name {
	case "epsilondb":
		return &epsilonDB{addr: addr}, nil
	case "postgres":
		return &postgresDB{url: "postgres://postgres:" + password + "@" + addr + "/postgres?sslmode=disable"}, nil
	case "mysql":
		return openMySQL(addr, maxConns)
	case "mongodb":
		return openMongo(addr, maxConns)
	}
	return nil, fmt.Errorf("unknown database %q", name)
}

// ---- EpsilonDB, over the Redis protocol ----

type epsilonDB struct{ addr string }

func (e *epsilonDB) client() *redis.Client {
	return redis.NewClient(&redis.Options{
		Addr:             e.addr,
		Protocol:         2,
		PoolSize:         1,
		MaxRetries:       -1, // a retry would hide a failure and distort the latency
		DialTimeout:      5 * time.Second,
		ReadTimeout:      10 * time.Minute,
		WriteTimeout:     10 * time.Minute,
		DisableIndentity: true,
	})
}

func (e *epsilonDB) Ping(ctx context.Context) error {
	client := e.client()
	defer client.Close()
	return client.Ping(ctx).Err()
}

func (e *epsilonDB) Setup(ctx context.Context) error { return nil }

func (e *epsilonDB) Connect(ctx context.Context) (Conn, error) {
	client := e.client()
	if err := client.Ping(ctx).Err(); err != nil {
		client.Close()
		return nil, err
	}
	return &epsilonConn{client}, nil
}

func (e *epsilonDB) Version(ctx context.Context) (string, error) {
	client := e.client()
	defer client.Close()
	info, err := client.Do(ctx, "INFO").Text()
	if err != nil {
		return "", err
	}
	for _, line := range strings.Split(info, "\r\n") {
		if version, ok := strings.CutPrefix(line, "epsilondb_version:"); ok {
			return version, nil
		}
	}
	return "", errors.New("INFO has no version")
}

func (e *epsilonDB) Checkpoint(ctx context.Context) error {
	client := e.client()
	defer client.Close()
	return client.Do(ctx, "SAVE").Err()
}

func (e *epsilonDB) Settle(ctx context.Context) error { return e.Checkpoint(ctx) }

func (e *epsilonDB) DataBytes(context.Context) (int64, error) { return -1, nil }

type epsilonConn struct{ client *redis.Client }

func (c *epsilonConn) BulkInsert(ctx context.Context, keys []string, values [][]byte) error {
	args := make([]any, 0, 1+2*len(keys))
	args = append(args, "MSET")
	for i, key := range keys {
		args = append(args, key, values[i])
	}
	return c.client.Do(ctx, args...).Err()
}

func (c *epsilonConn) Update(ctx context.Context, key string, value []byte) error {
	return c.client.Set(ctx, key, value, 0).Err()
}

func (c *epsilonConn) Get(ctx context.Context, key string) (int, error) {
	value, err := c.client.Get(ctx, key).Bytes()
	return len(value), err
}

func (c *epsilonConn) Scan(ctx context.Context, start, end string, limit int) (int, int, error) {
	reply, err := c.client.Do(ctx, "RANGE", start, end, "LIMIT", strconv.Itoa(limit)).Slice()
	if err != nil {
		return 0, 0, err
	}
	valueBytes := 0
	for i := 1; i < len(reply); i += 2 {
		value, ok := reply[i].(string)
		if !ok {
			return 0, 0, fmt.Errorf("RANGE returned a %T", reply[i])
		}
		valueBytes += len(value)
	}
	return len(reply) / 2, valueBytes, nil
}

func (c *epsilonConn) Close() { c.client.Close() }

// ---- PostgreSQL ----

type postgresDB struct{ url string }

func (p *postgresDB) exec(ctx context.Context, statements ...string) error {
	conn, err := pgx.Connect(ctx, p.url)
	if err != nil {
		return err
	}
	defer conn.Close(ctx)
	for _, statement := range statements {
		if _, err := conn.Exec(ctx, statement); err != nil {
			return fmt.Errorf("%s: %w", statement, err)
		}
	}
	return nil
}

func (p *postgresDB) scalar(ctx context.Context, query string, into any) error {
	conn, err := pgx.Connect(ctx, p.url)
	if err != nil {
		return err
	}
	defer conn.Close(ctx)
	return conn.QueryRow(ctx, query).Scan(into)
}

func (p *postgresDB) Ping(ctx context.Context) error { return p.exec(ctx, "SELECT 1") }

func (p *postgresDB) Setup(ctx context.Context) error {
	return p.exec(ctx, "DROP TABLE IF EXISTS kv", "CREATE TABLE kv (k bytea PRIMARY KEY, v bytea NOT NULL)")
}

func (p *postgresDB) Version(ctx context.Context) (version string, err error) {
	err = p.scalar(ctx, "SHOW server_version", &version)
	return
}

func (p *postgresDB) Checkpoint(ctx context.Context) error { return p.exec(ctx, "CHECKPOINT") }

func (p *postgresDB) Settle(ctx context.Context) error {
	return p.exec(ctx, "VACUUM ANALYZE kv", "CHECKPOINT")
}

func (p *postgresDB) DataBytes(ctx context.Context) (size int64, err error) {
	err = p.scalar(ctx, "SELECT pg_total_relation_size('kv')", &size)
	return
}

func (p *postgresDB) Connect(ctx context.Context) (Conn, error) {
	conn, err := pgx.Connect(ctx, p.url)
	if err != nil {
		return nil, err
	}
	for name, statement := range map[string]string{
		"update": "UPDATE kv SET v = $2 WHERE k = $1",
		"get":    "SELECT v FROM kv WHERE k = $1",
		"scan":   "SELECT k, v FROM kv WHERE k >= $1 AND k < $2 ORDER BY k LIMIT $3",
	} {
		if _, err := conn.Prepare(ctx, name, statement); err != nil {
			conn.Close(ctx)
			return nil, err
		}
	}
	return &postgresConn{conn: conn, bulk: map[int]bool{}}, nil
}

type postgresConn struct {
	conn *pgx.Conn
	bulk map[int]bool // batch sizes that have a prepared insert
}

func (c *postgresConn) BulkInsert(ctx context.Context, keys []string, values [][]byte) error {
	name := "insert" + strconv.Itoa(len(keys))
	if !c.bulk[len(keys)] {
		var statement strings.Builder
		statement.WriteString("INSERT INTO kv (k, v) VALUES ")
		for i := range keys {
			if i > 0 {
				statement.WriteByte(',')
			}
			fmt.Fprintf(&statement, "($%d,$%d)", 2*i+1, 2*i+2)
		}
		if _, err := c.conn.Prepare(ctx, name, statement.String()); err != nil {
			return err
		}
		c.bulk[len(keys)] = true
	}
	args := make([]any, 0, 2*len(keys))
	for i, key := range keys {
		args = append(args, []byte(key), values[i])
	}
	_, err := c.conn.Exec(ctx, name, args...)
	return err
}

func (c *postgresConn) Update(ctx context.Context, key string, value []byte) error {
	tag, err := c.conn.Exec(ctx, "update", []byte(key), value)
	if err == nil && tag.RowsAffected() != 1 {
		err = fmt.Errorf("update of %s changed %d rows", key, tag.RowsAffected())
	}
	return err
}

func (c *postgresConn) Get(ctx context.Context, key string) (int, error) {
	var value []byte
	err := c.conn.QueryRow(ctx, "get", []byte(key)).Scan(&value)
	return len(value), err
}

func (c *postgresConn) Scan(ctx context.Context, start, end string, limit int) (int, int, error) {
	result, err := c.conn.Query(ctx, "scan", []byte(start), []byte(end), limit)
	if err != nil {
		return 0, 0, err
	}
	defer result.Close()
	rows, valueBytes := 0, 0
	for result.Next() {
		var key, value []byte
		if err := result.Scan(&key, &value); err != nil {
			return 0, 0, err
		}
		rows++
		valueBytes += len(value)
	}
	return rows, valueBytes, result.Err()
}

func (c *postgresConn) Close() { c.conn.Close(context.Background()) }

// ---- MySQL ----

type mysqlDB struct{ pool *sql.DB }

func openMySQL(addr string, maxConns int) (Database, error) {
	config := mysql.NewConfig()
	config.User, config.Passwd, config.Net, config.Addr, config.DBName = "root", password, "tcp", addr, "bench"
	config.Timeout = 5 * time.Second
	config.ClientFoundRows = true // count matched rows, as PostgreSQL and MongoDB do
	connector, err := mysql.NewConnector(config)
	if err != nil {
		return nil, err
	}
	pool := sql.OpenDB(connector)
	pool.SetMaxOpenConns(maxConns + 1)
	pool.SetMaxIdleConns(maxConns + 1)
	return &mysqlDB{pool}, nil
}

func (m *mysqlDB) exec(ctx context.Context, statements ...string) error {
	// One connection for all of them: FLUSH ... FOR EXPORT holds a lock until UNLOCK.
	conn, err := m.pool.Conn(ctx)
	if err != nil {
		return err
	}
	defer conn.Close()
	for _, statement := range statements {
		if _, err := conn.ExecContext(ctx, statement); err != nil {
			return fmt.Errorf("%s: %w", statement, err)
		}
	}
	return nil
}

func (m *mysqlDB) Ping(ctx context.Context) error { return m.pool.PingContext(ctx) }

func (m *mysqlDB) Setup(ctx context.Context) error {
	return m.exec(ctx, "DROP TABLE IF EXISTS kv",
		"CREATE TABLE kv (k VARBINARY(16) PRIMARY KEY, v VARBINARY(4096) NOT NULL) ENGINE=InnoDB")
}

func (m *mysqlDB) Version(ctx context.Context) (version string, err error) {
	err = m.pool.QueryRowContext(ctx, "SELECT VERSION()").Scan(&version)
	return
}

func (m *mysqlDB) Checkpoint(ctx context.Context) error {
	return m.exec(ctx, "FLUSH TABLES kv FOR EXPORT", "UNLOCK TABLES")
}

func (m *mysqlDB) Settle(ctx context.Context) error {
	return m.exec(ctx, "ANALYZE TABLE kv", "FLUSH TABLES kv FOR EXPORT", "UNLOCK TABLES")
}

func (m *mysqlDB) DataBytes(context.Context) (int64, error) { return -1, nil }

func (m *mysqlDB) Connect(ctx context.Context) (Conn, error) {
	conn, err := m.pool.Conn(ctx)
	if err != nil {
		return nil, err
	}
	c := &mysqlConn{conn: conn, bulk: map[int]*sql.Stmt{}}
	for statement, into := range map[string]**sql.Stmt{
		"UPDATE kv SET v = ? WHERE k = ?":                               &c.update,
		"SELECT v FROM kv WHERE k = ?":                                  &c.get,
		"SELECT k, v FROM kv WHERE k >= ? AND k < ? ORDER BY k LIMIT ?": &c.scan,
	} {
		if *into, err = conn.PrepareContext(ctx, statement); err != nil {
			c.Close()
			return nil, err
		}
	}
	return c, nil
}

type mysqlConn struct {
	conn              *sql.Conn
	update, get, scan *sql.Stmt
	bulk              map[int]*sql.Stmt // prepared inserts by batch size
}

func (c *mysqlConn) BulkInsert(ctx context.Context, keys []string, values [][]byte) error {
	statement := c.bulk[len(keys)]
	if statement == nil {
		query := "INSERT INTO kv (k, v) VALUES " + strings.TrimSuffix(strings.Repeat("(?,?),", len(keys)), ",")
		var err error
		if statement, err = c.conn.PrepareContext(ctx, query); err != nil {
			return err
		}
		c.bulk[len(keys)] = statement
	}
	args := make([]any, 0, 2*len(keys))
	for i, key := range keys {
		args = append(args, []byte(key), values[i])
	}
	_, err := statement.ExecContext(ctx, args...)
	return err
}

func (c *mysqlConn) Update(ctx context.Context, key string, value []byte) error {
	result, err := c.update.ExecContext(ctx, value, []byte(key))
	if err != nil {
		return err
	}
	if changed, err := result.RowsAffected(); err != nil || changed != 1 {
		return fmt.Errorf("update of %s matched %d rows: %v", key, changed, err)
	}
	return nil
}

func (c *mysqlConn) Get(ctx context.Context, key string) (int, error) {
	var value []byte
	err := c.get.QueryRowContext(ctx, []byte(key)).Scan(&value)
	return len(value), err
}

func (c *mysqlConn) Scan(ctx context.Context, start, end string, limit int) (int, int, error) {
	result, err := c.scan.QueryContext(ctx, []byte(start), []byte(end), limit)
	if err != nil {
		return 0, 0, err
	}
	defer result.Close()
	rows, valueBytes := 0, 0
	for result.Next() {
		var key, value []byte
		if err := result.Scan(&key, &value); err != nil {
			return 0, 0, err
		}
		rows++
		valueBytes += len(value)
	}
	return rows, valueBytes, result.Err()
}

func (c *mysqlConn) Close() {
	for _, statement := range []*sql.Stmt{c.update, c.get, c.scan} {
		if statement != nil {
			statement.Close()
		}
	}
	for _, statement := range c.bulk {
		statement.Close()
	}
	c.conn.Close()
}

// ---- MongoDB ----

type mongoDB struct {
	client     *mongo.Client
	collection *mongo.Collection
}

type record struct {
	Key   string `bson:"_id"`
	Value []byte `bson:"v"`
}

func openMongo(addr string, maxConns int) (Database, error) {
	journaled := true
	client, err := mongo.Connect(options.Client().
		ApplyURI("mongodb://" + addr + "/?directConnection=true").
		SetMaxPoolSize(uint64(maxConns + 1)).
		SetWriteConcern(&writeconcern.WriteConcern{W: 1, Journal: &journaled}))
	if err != nil {
		return nil, err
	}
	return &mongoDB{client, client.Database("bench").Collection("kv")}, nil
}

func (m *mongoDB) Ping(ctx context.Context) error { return m.client.Ping(ctx, nil) }

func (m *mongoDB) Setup(ctx context.Context) error {
	if err := m.collection.Drop(ctx); err != nil {
		return err
	}
	return m.client.Database("bench").CreateCollection(ctx, "kv")
}

func (m *mongoDB) Connect(ctx context.Context) (Conn, error) {
	return &mongoConn{m.collection}, m.Ping(ctx)
}

func (m *mongoDB) Version(ctx context.Context) (string, error) {
	var info struct {
		Version string `bson:"version"`
	}
	err := m.client.Database("admin").RunCommand(ctx, bson.D{{Key: "buildInfo", Value: 1}}).Decode(&info)
	return info.Version, err
}

func (m *mongoDB) Checkpoint(ctx context.Context) error {
	return m.client.Database("admin").RunCommand(ctx, bson.D{{Key: "fsync", Value: 1}}).Err()
}

func (m *mongoDB) Settle(ctx context.Context) error { return m.Checkpoint(ctx) }

func (m *mongoDB) DataBytes(ctx context.Context) (int64, error) {
	cursor, err := m.collection.Aggregate(ctx, mongo.Pipeline{
		{{Key: "$collStats", Value: bson.D{{Key: "storageStats", Value: bson.D{}}}}},
	})
	if err != nil {
		return 0, err
	}
	var stats []struct {
		Storage struct {
			StorageSize    float64 `bson:"storageSize"`
			TotalIndexSize float64 `bson:"totalIndexSize"`
		} `bson:"storageStats"`
	}
	if err := cursor.All(ctx, &stats); err != nil {
		return 0, err
	}
	if len(stats) != 1 {
		return 0, fmt.Errorf("$collStats returned %d documents", len(stats))
	}
	return int64(stats[0].Storage.StorageSize + stats[0].Storage.TotalIndexSize), nil
}

type mongoConn struct{ collection *mongo.Collection }

func (c *mongoConn) BulkInsert(ctx context.Context, keys []string, values [][]byte) error {
	documents := make([]any, len(keys))
	for i, key := range keys {
		documents[i] = record{key, values[i]}
	}
	_, err := c.collection.InsertMany(ctx, documents, options.InsertMany().SetOrdered(false))
	return err
}

func (c *mongoConn) Update(ctx context.Context, key string, value []byte) error {
	result, err := c.collection.UpdateOne(ctx, bson.D{{Key: "_id", Value: key}},
		bson.D{{Key: "$set", Value: bson.D{{Key: "v", Value: value}}}})
	if err == nil && result.MatchedCount != 1 {
		err = fmt.Errorf("update of %s matched %d documents", key, result.MatchedCount)
	}
	return err
}

func (c *mongoConn) Get(ctx context.Context, key string) (int, error) {
	var found record
	err := c.collection.FindOne(ctx, bson.D{{Key: "_id", Value: key}}).Decode(&found)
	return len(found.Value), err
}

func (c *mongoConn) Scan(ctx context.Context, start, end string, limit int) (int, int, error) {
	cursor, err := c.collection.Find(ctx,
		bson.D{{Key: "_id", Value: bson.D{{Key: "$gte", Value: start}, {Key: "$lt", Value: end}}}},
		options.Find().SetSort(bson.D{{Key: "_id", Value: 1}}).SetLimit(int64(limit)).SetBatchSize(int32(limit+1)))
	if err != nil {
		return 0, 0, err
	}
	var found []record
	if err := cursor.All(ctx, &found); err != nil {
		return 0, 0, err
	}
	valueBytes := 0
	for _, r := range found {
		valueBytes += len(r.Value)
	}
	return len(found), valueBytes, nil
}

func (c *mongoConn) Close() {}
