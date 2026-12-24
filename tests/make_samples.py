# Builds Chrome-like and Firefox-like sample databases for the parser self-test.
import sqlite3, os, sys, uuid, shutil
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
p = os.path.join(out, "History")
for f in (p, p + "-journal"):
    if os.path.exists(f): os.remove(f)
db = sqlite3.connect(p)
db.execute("CREATE TABLE downloads (id INTEGER PRIMARY KEY,guid VARCHAR NOT NULL,current_path LONGVARCHAR NOT NULL,target_path LONGVARCHAR NOT NULL,start_time INTEGER NOT NULL,received_bytes INTEGER NOT NULL,total_bytes INTEGER NOT NULL,state INTEGER NOT NULL,danger_type INTEGER NOT NULL,interrupt_reason INTEGER NOT NULL,hash BLOB NOT NULL,end_time INTEGER NOT NULL,opened INTEGER NOT NULL,last_access_time INTEGER NOT NULL,transient INTEGER NOT NULL,referrer VARCHAR NOT NULL,site_url VARCHAR NOT NULL,embedder_download_data VARCHAR NOT NULL,tab_url VARCHAR NOT NULL,tab_referrer_url VARCHAR NOT NULL,http_method VARCHAR NOT NULL,by_ext_id VARCHAR NOT NULL,by_ext_name VARCHAR NOT NULL,etag VARCHAR NOT NULL,last_modified VARCHAR NOT NULL,mime_type VARCHAR(255) NOT NULL,original_mime_type VARCHAR(255) NOT NULL)")
db.execute("CREATE TABLE downloads_url_chains (id INTEGER NOT NULL,chain_index INTEGER NOT NULL,url LONGVARCHAR NOT NULL, PRIMARY KEY (id, chain_index))")
base = 13380000000000000  # ~2025 in Chrome microseconds
for i in range(1, 401):
    g = str(uuid.UUID(int=i)).upper()
    path = "C:\\Users\\test\\Downloads\\file_%03d_%s.exe" % (i, "x" * (i % 300))
    db.execute("INSERT INTO downloads VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
        (i, g, path, path, base + i * 1000000, 5000 + i, 5000 + i, 1, 0, 0, b"\x01\xab", base + i * 1000000 + 2500000, 0, 0, 0,
         "https://ref.example/%d" % i, "", "", "https://page.example/%d" % i, "", "GET", "", "", "", "", "application/octet-stream", ""))
    db.execute("INSERT INTO downloads_url_chains VALUES (?,?,?)", (i, 0, "https://dl.example/start/%d" % i))
    db.execute("INSERT INTO downloads_url_chains VALUES (?,?,?)", (i, 1, "https://cdn.example/final/%d" % i))
db.commit()
db.execute("DELETE FROM downloads WHERE id > 350")
db.execute("DELETE FROM downloads_url_chains WHERE id > 350")
db.commit(); db.close()

fp = os.path.join(out, "places.sqlite")
for f in (fp, fp + "-wal", fp + "-shm"):
    if os.path.exists(f): os.remove(f)
db = sqlite3.connect(fp)
db.execute("PRAGMA journal_mode=WAL")
db.execute("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url LONGVARCHAR, title LONGVARCHAR)")
db.execute("CREATE TABLE moz_historyvisits (id INTEGER PRIMARY KEY, from_visit INTEGER, place_id INTEGER, visit_date INTEGER, visit_type INTEGER, session INTEGER)")
db.execute("CREATE TABLE moz_anno_attributes (id INTEGER PRIMARY KEY, name VARCHAR(32) UNIQUE NOT NULL)")
db.execute("CREATE TABLE moz_annos (id INTEGER PRIMARY KEY, place_id INTEGER NOT NULL, anno_attribute_id INTEGER, content LONGVARCHAR, flags INTEGER DEFAULT 0, expiration INTEGER DEFAULT 0, type INTEGER DEFAULT 0, dateAdded INTEGER DEFAULT 0, lastModified INTEGER DEFAULT 0)")
db.execute("INSERT INTO moz_anno_attributes VALUES (1,'downloads/destinationFileURI'),(2,'downloads/metaData')")
db.execute("INSERT INTO moz_places VALUES (1,'https://site.example/page','p'),(2,'https://files.example/setup%20x.exe','f')")
db.execute("INSERT INTO moz_historyvisits VALUES (1,0,1,1,1,0),(2,1,2,2,7,0)")
db.execute("INSERT INTO moz_annos VALUES (1,2,1,'file:///C:/Users/test/Downloads/setup%20x.exe',0,0,0,1700000000000000,1700000000000000)")
db.execute("INSERT INTO moz_annos VALUES (2,2,2,'{\"state\":1,\"deleted\":false,\"endTime\":1700000005000,\"fileSize\":12345}',0,0,0,0,0)")
db.commit()
# keep the WAL: copy files while the connection is still open
shutil.copy(fp, fp + ".copy"); shutil.copy(fp + "-wal", fp + "-wal.copy")
db.close()
os.replace(fp + ".copy", fp); os.replace(fp + "-wal.copy", fp + "-wal")
