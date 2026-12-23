import asyncio
import contextlib
import os
import re
import time
from ..mailcenter.mailcenter import MailCenter
from ..util import ServerGroup
from ..util.tcpserver import TCPServer
from ..util.wrap import wrap_text
from .login import readline
from .pty import CommandHandler


DEFAULT_LOGIN_BANNER="\r\n(beeep... beep... MODEM connected...)\r\n*** Q&A STATION ***\r\n\r\n"
DEFAULT_LOGIN_PROMPT="SysOp: Hello, who's asking? Tell me your name: "
DEFAULT_UNKNOWN_USER="\r\nSysOp: Sorry, no such name here.\r\n"
DEFAULT_LOGIN_BYE="\r\nSysOp: Forget it, try again later.\r\n"

MAX_NAME_TRIES=3
MAIL_ID_RE=re.compile(r'^\s*\[Mail-ID:\s*(\d+)\]\s*$',re.M)
INBOX_WATCH_INTERVAL=0.02


class ZModemInboxServerInstance(TCPServer):
    def __init__(self,cfg):
        self._config=cfg
        super().__init__(cfg.get('port',8095),
                         host=cfg.get('host','127.0.0.1'),
                         max_conn=cfg.get('max_connection',None))

    async def handler(self,reader,writer):
        await self._run_session(reader,writer)

    async def _run_session(self,reader,writer):
        cfg=self._config
        mc=MailCenter.get_instance()
        if mc is None:
            self.logger.warning('MailCenter unavailable')
            return
        uid=await self._ask_username(reader,writer,mc)
        if uid is None:
            return
        inbox_dir=os.path.expanduser(cfg.get('inbox_dir','~/.zmodem-inbox'))
        spool=os.path.join(inbox_dir,
            f'{int(time.time())}-{os.getpid()}-{os.urandom(3).hex()}')
        os.makedirs(spool,exist_ok=True)
        order=[]
        try:
            await self._send_unread(reader,writer,uid)
            if not reader.at_eof():
                watcher=asyncio.create_task(self._watch_inbox(spool,order))
                try:
                    rounds=int(cfg.get('recv_rounds',0))
                    n=0
                    while not reader.at_eof() and (rounds==0 or n<rounds):
                        async with CommandHandler(reader,writer,
                                ['lrz','-y'],cwd=spool) as h:
                            pass
                        n+=1
                        self.logger.debug(f'lrz round {n} rc={h.returncode}')
                finally:
                    watcher.cancel()
                    with contextlib.suppress(asyncio.CancelledError):
                        await watcher
        finally:
            await self._deliver_inbox(spool,order,uid)

    async def _ask_username(self,reader,writer,mc):
        cfg=self._config
        enc=cfg.get('encoding','gbk')
        banner=cfg.get('login_banner',DEFAULT_LOGIN_BANNER)
        prompt=cfg.get('login_prompt',DEFAULT_LOGIN_PROMPT)
        unknown=cfg.get('unknown_user',DEFAULT_UNKNOWN_USER)
        bye=cfg.get('login_bye',DEFAULT_LOGIN_BYE)
        writer.write((banner+prompt).encode(enc,errors='replace'))
        await writer.drain()
        for i in range(MAX_NAME_TRIES):
            name=await readline(reader,writer,
                timeout=cfg.get('login_timeout'),echo=True)
            if name is None:
                return None
            name=name.decode(enc,errors='ignore').strip()
            uid=await mc.get_uid_by_name(name) if name else None
            if uid is not None:
                return uid
            text=unknown
            if i<MAX_NAME_TRIES-1:
                text+=prompt
            writer.write(text.encode(enc,errors='replace'))
            await writer.drain()
        writer.write(bye.encode(enc,errors='replace'))
        await writer.drain()
        return None

    async def _list_unread(self,mc,uid):
        ids=[]
        page=0
        while True:
            rows,_,_=await mc.mail_recv(uid,page)
            if not rows:
                break
            ids.extend(row['id'] for row in rows if row['status']==0)
            page+=1
        ids.sort()
        return ids

    async def _send_unread(self,reader,writer,uid):
        cfg=self._config
        mc=MailCenter.get_instance()
        if mc is None:
            return
        enc=cfg.get('encoding','gbk')
        width=int(cfg.get('wrap_width',76))
        out_dir=os.path.join(os.path.expanduser(
            cfg.get('inbox_dir','~/.zmodem-inbox')),'out')
        os.makedirs(out_dir,exist_ok=True)
        while not reader.at_eof():
            eids=await self._list_unread(mc,uid)
            if not eids:
                return
            for eid in eids:
                detail=await mc.mail_detail(uid,eid)
                if not detail:
                    continue
                mail=detail[0]
                path=os.path.join(out_dir,f'{eid}.txt')
                body=mail['body'].replace('\r\n','\n').replace('\r','\n').rstrip()
                body=wrap_text(body,width)
                text=f"{body}\n\n[Mail-ID: {mail['id']}]\n"
                text=text.replace('\n','\r\n')
                with open(path,'wb') as f:
                    f.write(text.encode(enc,errors='replace'))
                try:
                    async with CommandHandler(reader,writer,['lsz',path],
                            cwd=out_dir) as h:
                        pass
                finally:
                    with contextlib.suppress(OSError):
                        os.remove(path)
                if h.returncode!=0:
                    self.logger.warning(
                        f'lsz failed rc={h.returncode} email={eid}')
                    return
                await mc.mark_read(uid,eid)

    async def _watch_inbox(self,spool,order):
        seen=set()
        while True:
            try:
                names=os.listdir(spool)
            except OSError:
                names=[]
            for name in names:
                if name in seen or name.startswith('.'):
                    continue
                if not os.path.isfile(os.path.join(spool,name)):
                    continue
                seen.add(name)
                order.append(name)
            await asyncio.sleep(INBOX_WATCH_INTERVAL)

    async def _deliver_inbox(self,spool,order,uid):
        try:
            cfg=self._config
            files=[name for name in order
                if os.path.isfile(os.path.join(spool,name))]
            for name in os.listdir(spool):
                if name.startswith('.'):
                    continue
                if not os.path.isfile(os.path.join(spool,name)):
                    continue
                if name not in files:
                    files.append(name)
            if not files:
                with contextlib.suppress(OSError):
                    os.rmdir(spool)
                return
            texts=[]
            for name in files:
                with open(os.path.join(spool,name),'rb') as f:
                    raw=f.read()
                try:
                    text=raw.decode('utf-8')
                except UnicodeDecodeError:
                    text=raw.decode('gbk',errors='replace')
                texts.append(text)
            body='\n'.join(texts)
            prev_email_id=None
            for match in MAIL_ID_RE.finditer(body):
                prev_email_id=int(match.group(1))
            body=MAIL_ID_RE.sub('',body)
            mc=MailCenter.get_instance()
            if mc is None:
                self.logger.warning('MailCenter unavailable')
                return
            if await mc.get_addr_from_uid(uid) is None:
                self.logger.error(f'mail uid {uid} not in mail.users')
                return
            to_uid=cfg.get('mail_to_uid')
            if to_uid is None or await mc.get_addr_from_uid(to_uid) is None:
                self.logger.error(f'mail_to_uid {to_uid} invalid')
                return
            await mc.send(uid,[to_uid],[],'',body,prev_email_id)
            done_dir=os.path.join(os.path.dirname(spool),'done',
                                  os.path.basename(spool))
            os.makedirs(done_dir,exist_ok=True)
            for name in files:
                with contextlib.suppress(OSError):
                    os.replace(os.path.join(spool,name),
                               os.path.join(done_dir,name))
            with contextlib.suppress(OSError):
                os.rmdir(spool)
        except Exception as e:
            self.logger.error(e,exc_info=True)


class ZModemInboxServer(ServerGroup):
    def __init__(self,config):
        super().__init__(config[self.__class__.__name__],
                         ZModemInboxServerInstance)
