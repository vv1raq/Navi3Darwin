impl Parser {
    fn check_const_write(&self, expression: &Expr) -> Result<(), String> {
        match expression {
            Expr::Ident(name) if self.const_locals.contains(name) =>
                Err(format!("cannot modify const variable `{name}`")),
            Expr::Member(base, _, false) | Expr::Index(base, _) => self.check_const_write(base),
            _ => Ok(()),
        }
    }
    fn parse_attrs(&mut self) -> Result<Vec<Attr>, String> {
        let mut out = Vec::new();
        while self.at_op("[") && self.at_op_n(1, "[") {
            self.pos += 2;
            if self.at_op("]") {
                // empty `[[]]` is not meaningful but tolerate
                self.pos += 1;
                self.expect_op("]")?;
                continue;
            }
            loop {
                // Tolerate namespaced attributes like clang::fallthrough by consuming a scoped name.
                let mut name = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => {
                        // Unknown attribute form; skip to closing ]]
                        while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                            self.pos += 1;
                        }
                        break;
                    }
                };
                while self.at_op("::") {
                    // consume ::ident to form scoped attribute name
                    let save = self.pos;
                    self.pos += 1;
                    match self.peek().clone() {
                        Tok::Ident(s) => { self.pos += 1; name.push_str("::"); name.push_str(&s); }
                        _ => { self.pos = save; break; }
                    }
                }
                let mut args = Vec::new();
                if self.eat_op("(") {
                    if !self.at_op(")") {
                        loop {
                            match self.peek().clone() {
                                Tok::Int(v, _) => {
                                    self.pos += 1;
                                    args.push(AttrArg::Num(u32::try_from(v).unwrap_or(u32::MAX)));
                                }
                                Tok::Ident(s) => {
                                    self.pos += 1;
                                    // allow scoped idents inside args (rare but harmless)
                                    let mut ident = s;
                                    while self.at_op("::") {
                                        let save = self.pos;
                                        self.pos += 1;
                                        if let Tok::Ident(s2) = self.peek().clone() {
                                            self.pos += 1;
                                            ident.push_str("::");
                                            ident.push_str(&s2);
                                        } else {
                                            self.pos = save;
                                            break;
                                        }
                                    }
                                    if let Some(rest) = ident.strip_prefix("locn") {
                                        if let Ok(n) = rest.parse::<u32>() {
                                            args.push(AttrArg::Num(n));
                                        } else {
                                            args.push(AttrArg::Ident(ident));
                                        }
                                    } else if let Ok(n) = ident.parse::<u32>() {
                                        args.push(AttrArg::Num(n));
                                    } else {
                                        args.push(AttrArg::Ident(ident));
                                    }
                                }
                                Tok::Op(")") => break,
                                _ => {
                                    // Unknown arg token; skip conservatively
                                    self.pos += 1;
                                }
                            }
                            if self.eat_op(")") {
                                break;
                            }
                            if self.eat_op(",") {
                                if self.at_op(")") { self.pos += 1; break; }
                                continue;
                            }
                            // Unexpected token in args - skip to ')'
                            while !self.at_op(")") && !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                                self.pos += 1;
                            }
                            if self.eat_op(")") { break; }
                            break;
                        }
                    } else {
                        self.pos += 1;
                    }
                }
                out.push(Attr { name, args });
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            // consume closing ]]
            while !(self.at_op("]") && self.at_op_n(1, "]")) && !matches!(self.peek(), Tok::Eof) {
                // Be tolerant: skip unexpected junk inside attribute block
                self.pos += 1;
            }
            self.expect_op("]")?;
            self.expect_op("]")?;
        }
        Ok(out)
    }

    fn parse_block(&mut self) -> Result<Stmt, String> {
        let outer_names = self.local_names.clone();
        let outer_types = self.local_types.clone();
        let outer_constants = self.const_locals.clone();
        let outer_aliases = self.type_aliases.clone();
        let outer_enums = self.enum_values.clone();
        self.expect_op("{")?;
        let mut stmts = Vec::new();
        while !self.at_op("}") {
            if matches!(self.peek(), Tok::Eof) {
                return self.err("unterminated block (missing `}`)");
            }
            stmts.push(self.parse_stmt()?);
        }
        self.expect_op("}")?;
        self.local_names = outer_names;
        self.local_types = outer_types;
        self.const_locals = outer_constants;
        self.type_aliases = outer_aliases;
        self.enum_values = outer_enums;
        Ok(Stmt::Block(stmts))
    }

    fn starts_decl(&mut self) -> bool {
        let save = self.pos;
        let ok = (|| -> bool {
            let Ok(q) = self.parse_quals() else {
                return false;
            };
            if q.stage.is_some() {
                return false;
            }
            if self.at_ident("auto") {
                return true;
            }
            if self.parse_type(q.space).is_err() {
                return false;
            }
            matches!(self.peek(), Tok::Ident(_))
        })();
        self.pos = save;
        ok
    }

    fn parse_decl(&mut self) -> Result<Stmt, String> {
        let q = self.parse_quals()?;
        if q.stage.is_some() {
            return self.err("stage qualifier is not valid inside a function");
        }
        if self.at_ident("auto") {
            self.pos += 1;
            let mut decls = Vec::new();
            loop {
                let name = self.expect_ident()?;
                self.local_names.insert(name.clone());
                if !self.eat_op("=") {
                    return self.err("`auto` declaration requires an initializer");
                }
                let init = self.parse_assign()?;
                let inferred = self.unevaluated_type(&init);
                self.local_types.remove(&name);
                if let Some(ty) = inferred { self.local_types.insert(name.clone(), ty); }
                self.const_locals.remove(&name);
                if q.is_const { self.const_locals.insert(name.clone()); }
                decls.push(Stmt::DeclAuto(name, init));
                if self.eat_op(",") {
                    continue;
                }
                break;
            }
            self.expect_op(";")?;
            if decls.len() == 1 {
                return Ok(decls.pop().unwrap());
            }
            return Ok(Stmt::DeclGroup(decls));
        }
        let pty = self.parse_type(q.space)?;
        if pty.ty == Ty::Void {
            return self.err("variable cannot be declared with type void");
        }
        let mut decls = Vec::new();
        loop {
            let name = self.expect_ident()?;
            self.local_names.insert(name.clone());
            let mut ty = pty.ty.clone();
            let dims = self.parse_array_dims()?;
            for d in dims.into_iter().rev() {
                ty = Ty::Array(Box::new(ty), d);
            }
            self.local_types.insert(name.clone(), ty.clone());
            let init = if self.eat_op("=") {
                Some(self.parse_assign()?)
            } else {
                None
            };
            self.const_locals.remove(&name);
            if q.is_const && !matches!(ty, Ty::Ptr(..)) {
                if init.is_none() { return self.err(format!("const variable `{name}` requires an initializer")); }
                self.const_locals.insert(name.clone());
            }
            decls.push(Stmt::Decl(ty, name, init));
            if self.eat_op(",") {
                continue;
            }
            break;
        }
        self.expect_op(";")?;
        if decls.len() == 1 {
            Ok(decls.pop().unwrap())
        } else {
            Ok(Stmt::DeclGroup(decls))
        }
    }

    /// `for (T v : array) body`, desugared to an indexed loop over a copy of
    /// each element. Call after `for (`; returns `None` for an ordinary `for`.
    fn parse_range_for(&mut self) -> Result<Option<Stmt>, String> {
        let save = self.pos;
        if !self.starts_decl() {
            return Ok(None);
        }
        let q = self.parse_quals()?;
        let (ty, is_ref) = if self.eat_ident_kw("auto") {
            (None, self.eat_op("&"))
        } else {
            let p = self.parse_type(q.space)?;
            (Some(p.ty), p.is_ref)
        };
        let name = self.expect_ident()?;
        if !self.eat_op(":") {
            self.pos = save;
            return Ok(None);
        }
        if is_ref && !q.is_const {
            return self.err("range-for over a mutable reference is not supported");
        }
        let range = self.parse_expr()?;
        self.expect_op(")")?;
        let body = self.parse_stmt()?;
        // The token position makes the counter unique across nested loops.
        let counter = format!("__range{save}");
        let index = Expr::Ident(counter.clone());
        let size = Expr::Call(
            Box::new(Expr::Member(Box::new(range.clone()), "size".into(), false)),
            Vec::new(),
        );
        let int = Ty::Int(32, false);
        let item = Expr::Index(Box::new(range), Box::new(index.clone()));
        let element = match ty {
            Some(ty) => Stmt::Decl(ty, name, Some(item)),
            None => Stmt::DeclAuto(name, item),
        };
        Ok(Some(Stmt::For(
            Some(Box::new(Stmt::Decl(int, counter, Some(const_int_expr(0))))),
            Some(Expr::Binary(BinOp::Lt, Box::new(index.clone()), Box::new(size))),
            Some(Expr::Unary(UnOp::PreInc, Box::new(index))),
            Box::new(Stmt::Block(vec![element, body])),
        )))
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        // Skip statement-level attributes like [[clang::fallthrough]];
        if self.at_op("[") && self.at_op_n(1, "[") {
            let _ = self.parse_attrs()?;
            // fallthrough attribute may be followed by ';' or by the next statement/case label
            if self.eat_op(";") {
                return Ok(Stmt::Empty);
            }
            // continue parsing the actual statement
        }
        if self.at_op("{") {
            return self.parse_block();
        }
        if self.eat_op(";") {
            return Ok(Stmt::Empty);
        }
        if self.at_ident("static_assert") {
            self.parse_static_assert()?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("enum") {
            self.parse_enum()?;
            return Ok(Stmt::Empty);
        }
        if self.eat_ident_kw("discard") {
            self.expect_op(";")?;
            return Ok(Stmt::Discard);
        }
        if self.at_ident("using") {
            // local using alias: using X = Y;
            let save = self.pos;
            self.pos += 1;
            if let Tok::Ident(alias) = self.peek().clone() {
                self.pos += 1;
                if self.eat_op("=") {
                    let pty = self.parse_type(None)?;
                    let mut ty = pty.ty;
                    let dims = self.parse_array_dims()?;
                    for d in dims.into_iter().rev() { ty = Ty::Array(Box::new(ty), d); }
                    self.expect_op(";")?;
                    self.type_aliases.insert(alias, ty);
                    return Ok(Stmt::Empty);
                }
            }
            // unknown using form - skip to semicolon
            self.pos = save + 1;
            while !self.at_op(";") && !matches!(self.peek(), Tok::Eof) { self.pos += 1; }
            self.expect_op(";")?;
            return Ok(Stmt::Empty);
        }
        if self.at_ident("if") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let then = Box::new(self.parse_stmt()?);
            let els = if self.eat_ident_kw("else") {
                Some(Box::new(self.parse_stmt()?))
            } else {
                None
            };
            return Ok(Stmt::If(cond, then, els));
        }
        if self.at_ident("for") {
            let outer = (self.local_names.clone(), self.local_types.clone(), self.const_locals.clone());
            self.pos += 1;
            self.expect_op("(")?;
            if let Some(stmt) = self.parse_range_for()? {
                (self.local_names, self.local_types, self.const_locals) = outer;
                return Ok(stmt);
            }
            let init = if self.eat_op(";") {
                None
            } else if self.starts_decl() {
                Some(Box::new(self.parse_decl()?))
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(Box::new(Stmt::Expr(e)))
            };
            let cond = if self.eat_op(";") {
                None
            } else {
                let e = self.parse_expr()?;
                self.expect_op(";")?;
                Some(e)
            };
            let step = if self.eat_op(")") {
                None
            } else {
                let mut items = vec![self.parse_expr()?];
                while self.eat_op(",") {
                    items.push(self.parse_expr()?);
                }
                self.expect_op(")")?;
                if items.len() == 1 { items.pop() } else { Some(Expr::Comma(items)) }
            };
            let body = Box::new(self.parse_stmt()?);
            (self.local_names, self.local_types, self.const_locals) = outer;
            return Ok(Stmt::For(init, cond, step, body));
        }
        if self.at_ident("while") {
            self.pos += 1;
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            let body = Box::new(self.parse_stmt()?);
            return Ok(Stmt::While(cond, body));
        }
        if self.at_ident("do") {
            self.pos += 1;
            let body = Box::new(self.parse_stmt()?);
            if !self.eat_ident_kw("while") {
                return self.err("expected `while` after `do` body");
            }
            self.expect_op("(")?;
            let cond = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op(";")?;
            return Ok(Stmt::DoWhile(body, cond));
        }
        if self.eat_ident_kw("break") {
            self.expect_op(";")?;
            return Ok(Stmt::Break);
        }
        if self.eat_ident_kw("continue") {
            self.expect_op(";")?;
            return Ok(Stmt::Continue);
        }
        if self.eat_ident_kw("return") {
            if self.eat_op(";") {
                return Ok(Stmt::Return(None));
            }
            let e = self.parse_expr()?;
            self.expect_op(";")?;
            return Ok(Stmt::Return(Some(e)));
        }
        if self.at_ident("switch") {
            self.pos += 1;
            self.expect_op("(")?;
            let sel = self.parse_expr()?;
            self.expect_op(")")?;
            self.expect_op("{")?;
            let mut cases: Vec<SwitchCase> = Vec::new();
            while !self.eat_op("}") {
                if self.eat_ident_kw("case") {
                    let mut values = Vec::new();
                    loop {
                        values.push(self.parse_expr()?);
                        self.expect_op(":")?;
                        if !self.eat_ident_kw("case") {
                            break;
                        }
                    }
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values, body });
                } else if self.eat_ident_kw("default") {
                    self.expect_op(":")?;
                    let mut body = Vec::new();
                    while !self.at_ident("case") && !self.at_ident("default") && !self.at_op("}") {
                        body.push(self.parse_stmt()?);
                    }
                    cases.push(SwitchCase { values: Vec::new(), body });
                } else {
                    return self.err("expected `case`, `default`, or `}` in switch");
                }
            }
            return Ok(Stmt::Switch(sel, cases));
        }
        if self.starts_decl() {
            return self.parse_decl();
        }
        let e = self.parse_expr()?;
        self.expect_op(";")?;
        Ok(Stmt::Expr(e))
    }

    fn parse_expr(&mut self) -> Result<Expr, String> {
        let first = self.parse_assign()?;
        if !self.eat_op(",") {
            return Ok(first);
        }
        let mut items = vec![first];
        loop {
            items.push(self.parse_assign()?);
            if !self.eat_op(",") { break; }
        }
        Ok(Expr::Comma(items))
    }

    fn parse_assign(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_ternary()?;
        let op = match self.peek() {
            Tok::Op("=") => Some(AssignOp::Assign),
            Tok::Op("+=") => Some(AssignOp::Add),
            Tok::Op("-=") => Some(AssignOp::Sub),
            Tok::Op("*=") => Some(AssignOp::Mul),
            Tok::Op("/=") => Some(AssignOp::Div),
            Tok::Op("%=") => Some(AssignOp::Mod),
            Tok::Op("&=") => Some(AssignOp::And),
            Tok::Op("|=") => Some(AssignOp::Or),
            Tok::Op("^=") => Some(AssignOp::Xor),
            Tok::Op("<<=") => Some(AssignOp::Shl),
            Tok::Op(">>=") => Some(AssignOp::Shr),
            _ => None,
        };
        if let Some(op) = op {
            self.check_const_write(&lhs)?;
            if let Expr::Ident(name) = &lhs {
                if self.const_locals.contains(name) {
                    return self.err(format!("cannot assign to const variable `{name}`"));
                }
            }
            self.pos += 1;
            let rhs = self.parse_assign()?;
            return Ok(Expr::Assign(op, Box::new(lhs), Box::new(rhs)));
        }
        Ok(lhs)
    }

    fn parse_ternary(&mut self) -> Result<Expr, String> {
        let cond = self.parse_bin(0)?;
        if self.eat_op("?") {
            let a = self.parse_expr()?;
            self.expect_op(":")?;
            let b = self.parse_assign()?;
            return Ok(Expr::Ternary(Box::new(cond), Box::new(a), Box::new(b)));
        }
        Ok(cond)
    }

    fn parse_bin(&mut self, level: usize) -> Result<Expr, String> {
        if level >= 10 {
            return self.parse_unary();
        }
        let mut lhs = self.parse_bin(level + 1)?;
        loop {
            let op = match (level, self.peek()) {
                (0, Tok::Op("||")) => BinOp::Or,
                (1, Tok::Op("&&")) => BinOp::And,
                (2, Tok::Op("|")) => BinOp::BitOr,
                (3, Tok::Op("^")) => BinOp::BitXor,
                (4, Tok::Op("&")) => BinOp::BitAnd,
                (5, Tok::Op("==")) => BinOp::Eq,
                (5, Tok::Op("!=")) => BinOp::Ne,
                (6, Tok::Op("<")) => BinOp::Lt,
                (6, Tok::Op("<=")) => BinOp::Le,
                (6, Tok::Op(">")) => BinOp::Gt,
                (6, Tok::Op(">=")) => BinOp::Ge,
                (7, Tok::Op("<<")) => BinOp::Shl,
                (7, Tok::Op(">>")) => BinOp::Shr,
                (8, Tok::Op("+")) => BinOp::Add,
                (8, Tok::Op("-")) => BinOp::Sub,
                (9, Tok::Op("*")) => BinOp::Mul,
                (9, Tok::Op("/")) => BinOp::Div,
                (9, Tok::Op("%")) => BinOp::Mod,
                _ => break,
            };
            self.pos += 1;
            let rhs = self.parse_bin(level + 1)?;
            lhs = Expr::Binary(op, Box::new(lhs), Box::new(rhs));
        }
        Ok(lhs)
    }

    fn parse_unary(&mut self) -> Result<Expr, String> {
        let op = match self.peek() {
            Tok::Op("-") => Some(UnOp::Neg),
            Tok::Op("+") => Some(UnOp::Plus),
            Tok::Op("!") => Some(UnOp::Not),
            Tok::Op("~") => Some(UnOp::BitNot),
            Tok::Op("++") => Some(UnOp::PreInc),
            Tok::Op("--") => Some(UnOp::PreDec),
            Tok::Op("*") => Some(UnOp::Deref),
            Tok::Op("&") => Some(UnOp::AddrOf),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let e = self.parse_unary()?;
            if matches!(op, UnOp::PreInc | UnOp::PreDec) { self.check_const_write(&e)?; }
            return Ok(Expr::Unary(op, Box::new(e)));
        }
        self.parse_postfix()
    }

    fn parse_postfix(&mut self) -> Result<Expr, String> {
        let mut e = self.parse_primary()?;
        loop {
            if self.eat_op("(") {
                let args = self.parse_call_args(")")?;
                e = Expr::Call(Box::new(e), args);
            } else if self.eat_op("[") {
                let idx = self.parse_expr()?;
                self.expect_op("]")?;
                e = Expr::Index(Box::new(e), Box::new(idx));
            } else if self.eat_op(".") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, false);
            } else if self.eat_op("->") {
                let name = self.expect_ident()?;
                e = Expr::Member(Box::new(e), name, true);
            } else if self.eat_op("++") {
                self.check_const_write(&e)?;
                e = Expr::Unary(UnOp::PostInc, Box::new(e));
            } else if self.eat_op("--") {
                self.check_const_write(&e)?;
                e = Expr::Unary(UnOp::PostDec, Box::new(e));
            } else {
                break;
            }
        }
        Ok(e)
    }

    fn parse_call_args(&mut self, close: &str) -> Result<Vec<Expr>, String> {
        let mut args = Vec::new();
        if self.eat_op(close) {
            return Ok(args);
        }
        loop {
            args.push(self.parse_assign()?);
            if self.eat_op(close) {
                break;
            }
            self.expect_op(",")?;
        }
        Ok(args)
    }

    fn parse_primary(&mut self) -> Result<Expr, String> {
        match self.peek().clone() {
            Tok::Int(v, s) => {
                self.pos += 1;
                Ok(Expr::IntLit(v, s))
            }
            Tok::Float(v, s) => {
                self.pos += 1;
                Ok(Expr::FloatLit(v, s))
            }
            Tok::Op("(") => {
                // C-style cast: (type) unary-expr
                let save = self.pos;
                self.pos += 1; // '('
                let quals = self.parse_quals()?;
                if let Ok(pty) = self.parse_type(quals.space) {
                    if self.at_op(")") {
                        // Lookahead: only treat as cast if next token can start an expression/cast target.
                        let after = self.pos + 1;
                        let can_cast = matches!(
                            self.toks.get(after).map(|(t, _)| t),
                            Some(Tok::Ident(_))
                                | Some(Tok::Int(_, _))
                                | Some(Tok::Float(_, _))
                                | Some(Tok::Op("("))
                                | Some(Tok::Op("-"))
                                | Some(Tok::Op("+"))
                                | Some(Tok::Op("!"))
                                | Some(Tok::Op("~"))
                                | Some(Tok::Op("*"))
                                | Some(Tok::Op("&"))
                                | Some(Tok::Op("++"))
                                | Some(Tok::Op("--"))
                        );
                        // Avoid mis-parsing `(name)` where name is both type and var? Rare in MSL; prefer cast only for obvious cases.
                        let is_plain_type = matches!(pty.ty, Ty::Void|Ty::Bool|Ty::Int(_,_)|Ty::Float(_)|Ty::Vector(_,_)|Ty::PackedVector(_,_)|Ty::Matrix(_,_,_)|Ty::PackedMatrix(_,_,_)|Ty::Array(_,_)|Ty::Struct(_)|Ty::Image(_)|Ty::Sampler|Ty::Ptr(_,_)|Ty::BufArray(_,_,_)|Ty::RuntimeArray(_)|Ty::BufRuntimeArray(_,_)|Ty::SampledImage(_));
                        if can_cast && is_plain_type {
                            self.pos += 1; // ')'
                            let e = self.parse_unary()?;
                            return Ok(Expr::Cast(pty.ty, Box::new(e), CastKind::Convert));
                        }
                    }
                }
                // Not a cast; parse as parenthesized expression.
                self.pos = save;
                self.pos += 1;
                let e = self.parse_expr()?;
                self.expect_op(")")?;
                Ok(e)
            }
            Tok::Op("{") => {
                self.pos += 1;
                let mut items = Vec::new();
                if !self.at_op("}") {
                    loop {
                        items.push(self.parse_assign()?);
                        if !self.eat_op(",") {
                            break;
                        }
                        if self.at_op("}") {
                            break;
                        }
                    }
                }
                self.expect_op("}")?;
                Ok(Expr::InitList(items))
            }
            Tok::Ident(name) => {
                self.pos += 1;
                self.parse_ident_expr(name)
            }
            _ => self.err("unexpected token in expression"),
        }
    }

    fn is_template_type_name(name: &str) -> bool {
        matches!(name, "vec" | "array" | "matrix" | "atomic")
            || name.starts_with("texture")
            || name.starts_with("depth")
    }

    fn looks_like_ctor_name(&self, name: &str) -> bool {
        if Self::is_template_type_name(name) {
            return self.at_op("<");
        }
        if name == "sampler" {
            return false;
        }
        self.primitive_type(name).is_some()
            || self.vector_type(name).is_some()
            || self.matrix_type(name).is_some()
            || self.struct_names.contains_key(name)
            || self.type_aliases.contains_key(name)
    }

    // Resolve layout without lowering the operand: sizeof(x++) must never write x.
    fn size_operand(&mut self) -> Result<Ty, String> {
        if !self.eat_op("(") {
            let operand = self.parse_unary()?;
            return self.unevaluated_type(&operand).ok_or_else(|| "unknown sizeof operand".into());
        }
        let start = self.pos;
        if !matches!(self.peek(), Tok::Ident(n) if self.local_names.contains(n)) {
            let q = self.parse_quals()?;
            if let Ok(pty) = self.parse_type(q.space) {
                if self.eat_op(")") { return Ok(pty.ty); }
            }
        }
        self.pos = start;
        let expr = self.parse_expr()?;
        self.expect_op(")")?;
        self.unevaluated_type(&expr).ok_or_else(|| "unknown sizeof/alignof operand".into())
    }

    fn unevaluated_type(&self, expr: &Expr) -> Option<Ty> {
        match expr {
            Expr::Ident(n) if self.local_names.contains(n) => self.local_types.get(n).cloned(),
            Expr::Ident(n) => self.globals.iter().find(|g| g.name == *n).map(|g| g.ty.clone()),
            Expr::Construct(t, _) | Expr::Cast(t, ..) => Some(t.clone()),
            Expr::IntLit(_, suffix) => Some(Ty::Int(32, !matches!(suffix, Some('u' | 'U')))),
            Expr::BoolLit(_) => Some(Ty::Bool),
            Expr::FloatLit(_, suffix) => Some(Ty::Float(if matches!(suffix, Some('h' | 'H')) {16} else {32})),
            Expr::Unary(UnOp::AddrOf, x) => Some(Ty::Ptr(Box::new(self.unevaluated_type(x)?), STORAGE_FUNCTION)),
            Expr::Unary(UnOp::Deref, x) => match self.unevaluated_type(x)? {
                Ty::Ptr(t, _) => Some(*t), _ => None,
            },
            Expr::Unary(UnOp::PreInc | UnOp::PreDec | UnOp::PostInc | UnOp::PostDec, x)
            | Expr::Assign(_, x, _) => self.unevaluated_type(x),
            Expr::Unary(UnOp::Plus | UnOp::Neg | UnOp::BitNot, x) => {
                let ty = self.unevaluated_type(x)?;
                match ty {
                    Ty::Int(8 | 16, _) | Ty::Bool => Some(Ty::Int(32, true)),
                    Ty::Float(_) | Ty::Int(..) | Ty::Vector(..) => Some(ty),
                    _ => None,
                }
            }
            Expr::Unary(UnOp::Not, x) => match self.unevaluated_type(x)? {
                Ty::Vector(_, n) => Some(Ty::Vector(Box::new(Ty::Bool), n)),
                Ty::Int(..) | Ty::Float(_) | Ty::Bool => Some(Ty::Bool),
                _ => None,
            },
            Expr::Binary(op, a, b) => {
                let lhs = self.unevaluated_type(a)?;
                let rhs = self.unevaluated_type(b)?;
                if matches!(op, BinOp::Add | BinOp::Sub) && matches!(lhs, Ty::Ptr(..))
                    && matches!(rhs, Ty::Int(..)) { return Some(lhs); }
                if matches!(lhs, Ty::Struct(..)) || matches!(rhs, Ty::Struct(..)) { return None; }
                let common = Compiler::arithmetic_type(&lhs, &rhs).ok()?;
                match op {
                    BinOp::Eq | BinOp::Ne | BinOp::Gt | BinOp::Ge | BinOp::Lt | BinOp::Le |
                    BinOp::And | BinOp::Or => match common {
                        Ty::Vector(_, n) => Some(Ty::Vector(Box::new(Ty::Bool), n)),
                        _ => Some(Ty::Bool),
                    },
                    _ => Some(common),
                }
            }
            Expr::Ternary(_, a, b) =>
                Compiler::arithmetic_type(&self.unevaluated_type(a)?, &self.unevaluated_type(b)?).ok(),
            Expr::Index(x, _) => match self.unevaluated_type(x)? {
                Ty::Array(t, _) | Ty::Vector(t, _) | Ty::PackedVector(t, _) | Ty::Ptr(t, _) => Some(*t),
                Ty::Matrix(t, _, rows) => Some(Ty::Vector(t, rows)),
                _ => None,
            },
            Expr::Member(x, field, arrow) => {
                let mut base = self.unevaluated_type(x)?;
                if *arrow {
                    let Ty::Ptr(inner, _) = base else { return None };
                    base = *inner;
                }
                match base {
                    Ty::Struct(s) => self.structs.get(s as usize)?.fields.iter()
                        .find(|f| f.name == *field).map(|f| f.ty.clone()),
                    Ty::Vector(t, n) | Ty::PackedVector(t, n) if (1..=4).contains(&field.len()) => {
                        if !["xyzw", "rgba"].iter().any(|set| field.chars().all(|c|
                            set.find(c).is_some_and(|i| i < n as usize))) { return None; }
                        Some(if field.len() == 1 { *t } else { Ty::Vector(t, field.len() as u32) })
                    }
                    _ => None,
                }
            }
            Expr::Call(callee, args) => {
                let Expr::Ident(name) = callee.as_ref() else { return None };
                let mut funcs = self.funcs.iter().filter(|f| f.name == *name && f.params.len() == args.len());
                let first = funcs.next()?;
                funcs.all(|f| f.ret == first.ret).then(|| first.ret.clone())
            }
            Expr::Comma(items) => self.unevaluated_type(items.last()?),
            _ => None,
        }
    }

    fn parse_ident_expr(&mut self, name: String) -> Result<Expr, String> {
        let name = if self.local_names.contains(&name) || self.at_op("::") {
            name
        } else { self.resolve_name(&name)? };
        if name == "true" {
            return Ok(Expr::BoolLit(true));
        }
        if name == "false" {
            return Ok(Expr::BoolLit(false));
        }
        if name == "sizeof" || name == "alignof" {
            let is_align = name == "alignof";
            let ty = self.size_operand()?;
            let (size, align) = msl_type_size_align(&ty, &self.structs)?;
            return Ok(const_int_expr(i64::from(if is_align { align } else { size })));
        }
        if let Some(&v) = self.enum_values.get(&name) {
            return Ok(const_int_expr(v));
        }
        if let Some(v) = memory_order_value(&name) {
            return Ok(const_int_expr(v));
        }
        if name == "metal" && self.eat_op("::") {
            let next = self.expect_ident()?;
            return self.parse_ident_expr(next);
        }
        // Generic scoped identifier: fast::sin, mem_flags::mem_threadgroup, simd_sum etc.
        if self.at_op("::") && name != "as_type" && name != "static_cast" && name != "reinterpret_cast" {
            // Peek ahead: if it looks like Type::member-or-enum-value (not a template type cast handled above)
            // consume the chain into a single scoped name.
            let mut scoped = name.clone();
            let save = self.pos;
            while self.eat_op("::") {
                let next = match self.peek().clone() {
                    Tok::Ident(s) => { self.pos += 1; s }
                    _ => { self.pos = save; return Ok(Expr::Ident(name)); }
                };
                scoped.push_str("::");
                scoped.push_str(&next);
                // If this becomes a known cast-like pattern, bail out (handled by callers).
                if (scoped.ends_with("as_type") || scoped.ends_with("static_cast") || scoped.ends_with("reinterpret_cast")) && self.at_op("<") {
                    // let caller logic handle? too late; just keep scoped
                }
            }
            // Map common scoped constants
            match scoped.as_str() {
                "mem_flags::mem_none" => return Ok(Expr::IntLit(0, None)),
                "mem_flags::mem_threadgroup" => return Ok(Expr::IntLit(1, None)),
                "mem_flags::mem_device" => return Ok(Expr::IntLit(2, None)),
                "mem_flags::mem_texture" => return Ok(Expr::IntLit(4, None)),
                "mem_flags::mem_threadgroup_imageblock" => return Ok(Expr::IntLit(8, None)),
                "component::x" => return Ok(Expr::IntLit(0, None)),
                "component::y" => return Ok(Expr::IntLit(1, None)),
                "component::z" => return Ok(Expr::IntLit(2, None)),
                "component::w" => return Ok(Expr::IntLit(3, None)),
                _ => {}
            }
            if let Some(&v) = self.enum_values.get(&scoped) {
                return Ok(const_int_expr(v));
            }
            if let Some(v) = memory_order_value(&scoped) {
                return Ok(const_int_expr(v));
            }
            // Strip fast::/precise:: namespace for function names
            if let Some(rest) = scoped.strip_prefix("fast::") {
                return self.parse_ident_expr(rest.to_string());
            }
            if let Some(rest) = scoped.strip_prefix("precise::") {
                return self.parse_ident_expr(rest.to_string());
            }
            // If it ended up as just an identifier-like scoped name, treat as ident (may be function)
            let scoped = self.resolve_name(&scoped)?;
            if self.looks_like_ctor_name(&scoped) && self.eat_op("(") {
                let ty = self.parse_known_type(&scoped)?;
                return Ok(Expr::Construct(ty, self.parse_call_args(")")?));
            }
            return Ok(Expr::Ident(scoped));
        }
        if name == "as_type" && self.at_op("<") {
            self.pos += 1;
            let ty = self.parse_type(None)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            return Ok(Expr::Cast(ty, Box::new(e), CastKind::Bitcast));
        }
        if (name == "static_cast" || name == "reinterpret_cast") && self.at_op("<") {
            self.pos += 1;
            let quals = self.parse_quals()?;
            let ty = self.parse_type(quals.space)?.ty;
            self.expect_op(">")?;
            self.expect_op("(")?;
            let e = self.parse_expr()?;
            self.expect_op(")")?;
            let kind = if name == "reinterpret_cast" {
                CastKind::Bitcast
            } else {
                CastKind::Convert
            };
            return Ok(Expr::Cast(ty, Box::new(e), kind));
        }
        if self.at_op("<") && self.template_funcs.iter().any(|t| t.func.name == name) {
            self.pos += 1;
            let mut types = Vec::new();
            loop {
                types.push(self.parse_type(None)?.ty);
                if !self.eat_op(",") {
                    break;
                }
            }
            self.expect_op(">")?;
            self.expect_op("(")?;
            let args = self.parse_call_args(")")?;
            return Ok(Expr::TemplateCall(name, types, args));
        }
        if self.looks_like_ctor_name(&name) && self.at_op("{") {
            let ty = self.parse_known_type(&name)?;
            self.pos += 1;
            let args = self.parse_call_args("}")?;
            return Ok(Expr::Construct(ty, args));
        }
        if self.looks_like_ctor_name(&name) && (self.at_op("(") || self.at_op("<")) {
            let save = self.pos;
            let ty_res = if name == "metal" {
                Err("metal".to_string())
            } else {
                let ty = if self.at_op("<") {
                    self.parse_template_type(&name)
                } else {
                    self.parse_known_type(&name)
                };
                ty
            };
            match ty_res {
                Ok(ty) if self.at_op("(") => {
                    self.pos += 1;
                    let args = self.parse_call_args(")")?;
                    return Ok(Expr::Construct(ty, args));
                }
                _ => {
                    self.pos = save;
                }
            }
        }
        Ok(Expr::Ident(name))
    }

    fn parse_known_type(&self, name: &str) -> Result<Ty, String> {
        if let Some(t) = self.primitive_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.vector_type(name) {
            return Ok(t);
        }
        if let Some(t) = self.matrix_type(name) {
            return Ok(t);
        }
        if let Some(&id) = self.struct_names.get(name) {
            return Ok(Ty::Struct(id));
        }
        if let Some(t) = self.type_aliases.get(name) {
            return Ok(t.clone());
        }
        Err(format!("`{name}` is not a known type"))
    }
}
