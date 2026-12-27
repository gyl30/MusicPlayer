use player_core::{Command, Player};
use rusqlite::Connection;

#[test]
fn identical_names_keep_distinct_ids_and_existing_memberships() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("library.sqlite3");
    let db = Connection::open(&path).unwrap();
    db.execute_batch("
        CREATE TABLE lists(id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT UNIQUE NOT NULL);
        CREATE TABLE tracks(id INTEGER PRIMARY KEY AUTOINCREMENT, path TEXT UNIQUE NOT NULL,
            title TEXT NOT NULL, artist TEXT NOT NULL, album TEXT NOT NULL, duration INTEGER NOT NULL);
        CREATE TABLE entries(list INTEGER NOT NULL REFERENCES lists(id) ON DELETE CASCADE,
            track INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,
            position INTEGER NOT NULL, PRIMARY KEY(list,track));
        INSERT INTO lists VALUES(5,'出行'),(6,'备份'),(9,'删除');
        DELETE FROM lists WHERE id=9;
        INSERT INTO tracks VALUES(1,'a.wav','甲','','',1000),(2,'b.wav','乙','','',1200);
        INSERT INTO entries VALUES(5,2,0),(5,1,1),(6,1,0);
        CREATE TABLE sessions(ui TEXT PRIMARY KEY, state TEXT NOT NULL);
        INSERT INTO sessions VALUES('other','untouched');
    ").unwrap();
    for pass in 0..2 {
        let player = Player::open(dir.path(), "names").unwrap();
        if pass == 0 {
            player.send(Command::Create("出行".into()));
            player.send(Command::Rename(6, "出行".into()));
            player.send(Command::Open(Some(5)));
        }
        drop(player);
        let mut lists = db
            .prepare("SELECT id FROM lists WHERE name='出行' ORDER BY id")
            .unwrap();
        let ids: Vec<i64> = lists
            .query_map([], |row| row.get(0))
            .unwrap()
            .collect::<Result<_, _>>()
            .unwrap();
        assert_eq!(ids, [5, 6, 10]);
        assert_eq!(
            db.query_row("SELECT state FROM sessions WHERE ui='other'", [], |row| row
                .get::<_, String>(0))
                .unwrap(),
            "untouched"
        );
        assert_eq!(
            db.query_row("SELECT count(*) FROM pragma_foreign_key_check", [], |row| {
                row.get::<_, i64>(0)
            })
            .unwrap(),
            0
        );
        let view = Player::open(dir.path(), "names").unwrap().snapshot();
        assert_eq!(
            view.tree[0].tracks.iter().map(|t| t.id).collect::<Vec<_>>(),
            [2, 1]
        );
        assert_eq!(view.tree[1].tracks[0].id, 1);
        assert!(view.tree[2].tracks.is_empty());
    }
}
