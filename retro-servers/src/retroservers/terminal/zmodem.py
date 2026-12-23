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
        try:
            await self._send_unread(reader,writer,uid)
            if not reader.at_eof():
                rounds=int(cfg.get('recv_rounds',0))
                n=0
                while not reader.at_eof() and (rounds==0 or n<rounds):
                    os.makedirs(spool,exist_ok=True)
                    async with CommandHandler(reader,writer,
                            ['lrz','-y'],cwd=spool) as h:
                        pass
                    n+=1
                    self.logger.debug(f'lrz round {n} rc={h.returncode}')
                    await self._process_inbox(spool,uid)
        finally:
            await self._process_inbox(spool,uid)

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
        inbox_dir=os.path.expanduser(cfg.get('inbox_dir','~/.zmodem-inbox'))
        while not reader.at_eof():
            eids=await self._list_unread(mc,uid)
            if not eids:
                return
            for eid in eids:
                detail=await mc.mail_detail(uid,eid)
                if not detail:
                    continue
                mail=detail[0]
                body=mail['body'].replace('\r\n','\n').replace('\r','\n').rstrip()
                body=wrap_text(body,width)
                text=f"{body}\n\n[Mail-ID: {mail['id']}]\n"
                text=text.replace('\n','\r\n')
                data=text.encode(enc,errors='replace')
                async with CommandHandler(reader,writer,['lsz','-'],
                        cwd=inbox_dir,stdin_data=data,
                        env={'ONAME':f'{eid}.txt'}) as h:
                    pass
                if h.returncode!=0:
                    self.logger.warning(
                        f'lsz failed rc={h.returncode} email={eid}')
                    return
                await mc.mark_read(uid,eid)

    async def _process_inbox(self,spool,uid):
        """spool 里每个文件单独成一封邮件，收完一个就立即处理。"""
        try:
            cfg=self._config
            if not os.path.isdir(spool):
                return
            files=[]
            for name in sorted(os.listdir(spool)):
                if name.startswith('.'):
                    continue
                if os.path.isfile(os.path.join(spool,name)):
                    files.append(name)
            if not files:
                with contextlib.suppress(OSError):
                    os.rmdir(spool)
                return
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
            for name in files:
                try:
                    await self._deliver_one(spool,name,uid,to_uid,mc)
                except Exception as e:
                    self.logger.error(e,exc_info=True)
                finally:
                    with contextlib.suppress(OSError):
                        os.remove(os.path.join(spool,name))
            with contextlib.suppress(OSError):
                os.rmdir(spool)
        except Exception as e:
            self.logger.error(e,exc_info=True)

    async def _deliver_one(self,spool,name,uid,to_uid,mc):
        path=os.path.join(spool,name)
        with open(path,'rb') as f:
            raw=f.read()
        try:
            text=raw.decode('utf-8')
        except UnicodeDecodeError:
            text=raw.decode('gbk',errors='replace')
        prev_email_id=None
        for match in MAIL_ID_RE.finditer(text):
            prev_email_id=int(match.group(1))
        body=MAIL_ID_RE.sub('',text)
        await mc.send(uid,[to_uid],[],'',body,prev_email_id)


class ZModemInboxServer(ServerGroup):
    def __init__(self,config):
        super().__init__(config[self.__class__.__name__],
                         ZModemInboxServerInstance)
