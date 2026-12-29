BEGIN;
WITH RECURSIVE ids(i) AS (VALUES(2) UNION ALL SELECT i+1 FROM ids WHERE i<40)
INSERT INTO lists SELECT i, '歌单 '||i FROM ids;

WITH RECURSIVE ids(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM ids WHERE i<10000)
INSERT INTO tracks(id,path,title,artist,album,duration)
SELECT i, 'music/'||i||'.wav', '曲目 '||i, 'Artist '||(i%100), '唱片', 180000 FROM ids;

INSERT INTO entries SELECT lists.id, tracks.id, tracks.id FROM tracks CROSS JOIN lists
WHERE (tracks.id-1)/1000 = (lists.id-1)%10;
COMMIT;
