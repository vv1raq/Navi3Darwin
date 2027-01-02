// Checks that do not depend on SPIR-V emission or entry-point reachability.
fn validate_semantics(module: &Module) -> Result<(), String> {
    let mut forwarding = HashMap::new();
    for function in &module.funcs {
        if module.funcs.iter().filter(|f| f.name == function.name).count() != 1 { continue; }
        if !matches!(function.ret, Ty::Ptr(..)) { continue; }
        if let Some(Stmt::Block(statements)) = &function.body {
            if let [Stmt::Return(Some(Expr::Ident(name)))] = statements.as_slice() {
                if let Some(index) = function.params.iter().position(|p| p.name == *name) {
                    forwarding.insert(function.name.clone(), index);
                }
            }
        }
    }
    for function in module.funcs.iter().chain(module.template_funcs.iter().map(|t| &t.func)) {
        if let Some(symbol) = function.name.rsplit("::").next().and_then(|n| n.strip_prefix("operator"))
            .filter(|s| !s.is_empty() && !s.starts_with(char::is_alphanumeric) && !s.starts_with('_')) {
            let member = function.params.first().is_some_and(|p| p.name == "this");
            let count = function.params.len();
            let valid = match symbol {
                "()" => member,
                "[]" => member && count == 2,
                "!" | "~" => count == 1,
                "+" | "-" => count == 1 || count == 2,
                _ => count == 2,
            };
            if !valid || function.stage.is_some() {
                return Err(format!("invalid signature for operator{symbol}"));
            }
            if !function.params.iter().any(|p| matches!(p.ty, Ty::Struct(_)) ||
                (p.is_ref && matches!(&p.ty, Ty::Ptr(inner, _) if matches!(**inner, Ty::Struct(_))))) {
                return Err(format!("operator{symbol} requires a class operand"));
            }
        }
        let Some(body) = &function.body else { continue; };
        let mut checker = StatementChecker {
            origins: vec![HashMap::new()],
            forwarding: forwarding.clone(),
            reference_parameters: function.params.iter().filter(|p| p.is_ref).map(|p| p.name.clone()).collect(),
            types: vec![HashMap::new()],
            return_type: function.ret.clone(),
            scopes: vec![HashSet::new()],
            loops: 0,
            switches: 0,
            returns_void: function.ret == Ty::Void,
            stage: function.stage,
        };
        for parameter in &function.params {
            checker.declare(&parameter.name)?;
            let value_type = match (&parameter.ty, parameter.is_ref) {
                (Ty::Ptr(element, _), true) => (**element).clone(),
                _ => parameter.ty.clone(),
            };
            checker.types[0].insert(parameter.name.clone(), value_type);
        }
        let result = match body {
            Stmt::Block(statements) => checker.statements(statements),
            statement => checker.statement(statement),
        };
        result.map_err(|error| format!("semantic error in `{}`: {error}", function.name))?;
    }
    Ok(())
}

struct StatementChecker {
    origins: Vec<HashMap<String, bool>>,
    forwarding: HashMap<String, usize>,
    reference_parameters: HashSet<String>,
    types: Vec<HashMap<String, Ty>>,
    return_type: Ty,
    scopes: Vec<HashSet<String>>,
    loops: usize,
    switches: usize,
    returns_void: bool,
    stage: Option<Stage>,
}

impl StatementChecker {
    fn points_to_automatic(&self, expression: &Expr) -> bool {
        match expression {
            Expr::Unary(UnOp::AddrOf, operand) => match operand.as_ref() {
                Expr::Ident(name) => self.scopes.iter().any(|scope| scope.contains(name))
                    && !(self.reference_parameters.contains(name)
                        && self.scopes.iter().skip(1).all(|scope| !scope.contains(name))),
                Expr::Index(base, _) if matches!(self.expression_type(base), Some(Ty::Ptr(..))) =>
                    self.points_to_automatic(base),
                Expr::Member(base, _, false) | Expr::Index(base, _) =>
                    self.points_to_automatic(&Expr::Unary(UnOp::AddrOf, base.clone())),
                _ => false,
            },
            Expr::Ident(name) => self.origins.iter().rev().find_map(|scope| scope.get(name)).copied().unwrap_or(false),
            Expr::Cast(_, value, _) => self.points_to_automatic(value),
            Expr::Ternary(_, yes, no) => self.points_to_automatic(yes) || self.points_to_automatic(no),
            Expr::Binary(BinOp::Add | BinOp::Sub, left, right) =>
                self.points_to_automatic(left) || self.points_to_automatic(right),
            Expr::Call(callee, arguments) => match callee.as_ref() {
                Expr::Ident(name) => self.forwarding.get(name).and_then(|index| arguments.get(*index))
                    .is_some_and(|argument| self.points_to_automatic(argument)),
                _ => false,
            },
            _ => false,
        }
    }

    fn expression_type(&self, expression: &Expr) -> Option<Ty> {
        match expression {
            Expr::IntLit(_, _) => Some(Ty::Int(32, true)),
            Expr::FloatLit(_, _) => Some(Ty::Float(32)),
            Expr::BoolLit(_) => Some(Ty::Bool),
            Expr::Ident(name) => self.types.iter().rev().find_map(|scope| scope.get(name)).cloned(),
            Expr::Construct(ty, _) | Expr::Cast(ty, _, _) => Some(ty.clone()),
            Expr::Unary(UnOp::AddrOf, operand) => self.expression_type(operand)
                .map(|ty| Ty::Ptr(Box::new(ty), STORAGE_FUNCTION)),
            Expr::Unary(UnOp::Deref, operand) => match self.expression_type(operand)? {
                Ty::Ptr(element, _) => Some(*element),
                _ => None,
            },
            Expr::Unary(_, operand) => self.expression_type(operand),
            Expr::Index(base, _) => match self.expression_type(base)? {
                Ty::Array(element, _) | Ty::Vector(element, _) | Ty::PackedVector(element, _)
                | Ty::Ptr(element, _) => Some(*element),
                _ => None,
            },
            Expr::Assign(_, target, _) => self.expression_type(target),
            Expr::Comma(items) => items.last().and_then(|item| self.expression_type(item)),
            _ => None,
        }
    }

    fn check_conversion(&self, value: &Expr, target: &Ty) -> Result<(), String> {
        let Some(source) = self.expression_type(value) else { return Ok(()); };
        if source == *target { return Ok(()); }
        let numeric = |ty: &Ty| matches!(ty, Ty::Bool | Ty::Int(..) | Ty::Float(_));
        if numeric(&source) && numeric(target) { return Ok(()); }
        match (&source, target) {
            (Ty::Ptr(a, sa), Ty::Ptr(b, sb)) if a == b && sa == sb => Ok(()),
            // Dependent types are checked after template substitution.
            (Ty::Struct(id), _) | (_, Ty::Struct(id)) if (*id & 0xFFFF_0000) == 0xFFFF_0000 => Ok(()),
            // Vector splats and packed conversions remain checked by lowering.
            (_, Ty::Vector(..) | Ty::PackedVector(..)) | (Ty::Vector(..) | Ty::PackedVector(..), _) => Ok(()),
            _ => Err(format!("cannot implicitly convert {source:?} to {target:?}")),
        }
    }

    fn expression(&mut self, expression: &Expr) -> Result<(), String> {
        fn assignable(expression: &Expr) -> bool {
            matches!(expression, Expr::Ident(_) | Expr::Member(..) | Expr::Index(..)
                | Expr::Unary(UnOp::Deref, _))
        }
        match expression {
            Expr::Assign(op, target, value) => {
                if !assignable(target) { return Err("assignment requires a modifiable lvalue".into()); }
                self.expression(target)?;
                if let Some(ty) = self.expression_type(target) {
                    if matches!(ty, Ty::Ptr(..)) && *op != AssignOp::Assign {
                        if !matches!(op, AssignOp::Add | AssignOp::Sub)
                            || self.expression_type(value).is_some_and(|t| !matches!(t, Ty::Int(..))) {
                            return Err("pointer update requires an integer offset".into());
                        }
                    } else { self.check_conversion(value, &ty)?; }
                }
                self.expression(value)?;
                if let Expr::Ident(n) = target.as_ref() {
                    if matches!(self.expression_type(target), Some(Ty::Ptr(..))) && self.points_to_automatic(value) {
                        // Keep a possible local origin across conditional assignments.
                        if let Some(origin) = self.origins.iter_mut().rev().find_map(|s| s.get_mut(n)) {
                            *origin = true;
                        }
                    }
                }
                Ok(())
            }
            Expr::Unary(operation, operand) => {
                if matches!(operation, UnOp::PreInc | UnOp::PreDec | UnOp::PostInc | UnOp::PostDec | UnOp::AddrOf)
                    && !assignable(operand)
                { return Err("operation requires an lvalue".into()); }
                self.expression(operand)
            }
            Expr::Binary(_, left, right) | Expr::Index(left, right) => {
                self.expression(left)?;
                self.expression(right)
            }
            Expr::Ternary(condition, yes, no) => {
                self.expression(condition)?;
                self.expression(yes)?;
                self.expression(no)
            }
            Expr::Call(callee, arguments) => {
                self.expression(callee)?;
                arguments.iter().try_for_each(|argument| self.expression(argument))
            }
            Expr::Construct(_, arguments) | Expr::TemplateCall(_, _, arguments)
            | Expr::InitList(arguments) | Expr::Comma(arguments) => {
                arguments.iter().try_for_each(|argument| self.expression(argument))
            }
            Expr::Cast(target @ Ty::Ptr(..), value, _) => {
                self.check_conversion(value, target)?;
                self.expression(value)
            }
            Expr::Cast(_, value, _) | Expr::Member(value, _, _) => self.expression(value),
            _ => Ok(()),
        }
    }

    fn declare(&mut self, name: &str) -> Result<(), String> {
        if !self.scopes.last_mut().unwrap().insert(name.to_owned()) {
            return Err(format!("redeclaration of `{name}` in the same scope"));
        }
        Ok(())
    }

    fn statements(&mut self, statements: &[Stmt]) -> Result<(), String> {
        for statement in statements { self.statement(statement)?; }
        Ok(())
    }

    fn scoped(&mut self, statement: &Stmt) -> Result<(), String> {
        self.scopes.push(HashSet::new());
        self.types.push(HashMap::new());
        self.origins.push(HashMap::new());
        let result = match statement {
            Stmt::Block(statements) => self.statements(statements),
            statement => self.statement(statement),
        };
        self.scopes.pop();
        self.types.pop();
        self.origins.pop();
        result
    }

    fn statement(&mut self, statement: &Stmt) -> Result<(), String> {
        if let Stmt::Return(Some(value)) = statement {
            if matches!(self.return_type, Ty::Ptr(..)) && self.points_to_automatic(value) {
                return Err("returning pointer to automatic variable through an alias or call".into());
            }
        }
        match statement {
            Stmt::Expr(expression) | Stmt::DeclAuto(_, expression)
            | Stmt::Return(Some(expression)) => self.expression(expression)?,
            Stmt::Decl(_, _, Some(expression)) => self.expression(expression)?,
            Stmt::If(condition, _, _) | Stmt::While(condition, _)
            | Stmt::DoWhile(_, condition) | Stmt::Switch(condition, _) => self.expression(condition)?,
            Stmt::For(_, condition, step, _) => {
                if let Some(condition) = condition { self.expression(condition)?; }
                if let Some(step) = step { self.expression(step)?; }
            }
            _ => {}
        }
        if let Stmt::Return(Some(Expr::Unary(UnOp::AddrOf, operand))) = statement {
            if let Expr::Ident(name) = operand.as_ref() {
                if self.scopes.iter().any(|scope| scope.contains(name))
                    && !(self.reference_parameters.contains(name)
                        && self.scopes.iter().skip(1).all(|scope| !scope.contains(name))) {
                    return Err(format!("returning address of automatic variable `{name}`"));
                }
            }
        }
        match statement {
            Stmt::Block(_) => self.scoped(statement),
            Stmt::DeclGroup(declarations) => self.statements(declarations),
            Stmt::Decl(ty, name, initializer) => {
                if *ty == Ty::Void { return Err(format!("variable `{name}` has void type")); }
                if let Some(value) = initializer { self.check_conversion(value, ty)?; }
                self.declare(name)?;
                let local_origin = initializer.as_ref().is_some_and(|value| self.points_to_automatic(value));
                self.origins.last_mut().unwrap().insert(name.clone(), local_origin);
                self.types.last_mut().unwrap().insert(name.clone(), ty.clone());
                Ok(())
            }
            Stmt::DeclAuto(name, value) => {
                self.declare(name)?;
                let local_origin = self.points_to_automatic(value);
                self.origins.last_mut().unwrap().insert(name.clone(), local_origin);
                if let Some(ty) = self.expression_type(value) {
                    self.types.last_mut().unwrap().insert(name.clone(), ty);
                }
                Ok(())
            }
            Stmt::If(_, yes, no) => {
                self.scoped(yes)?;
                if let Some(no) = no { self.scoped(no)?; }
                Ok(())
            }
            Stmt::For(initializer, _, _, body) => {
                self.scopes.push(HashSet::new());
                self.types.push(HashMap::new());
                self.origins.push(HashMap::new());
                self.loops += 1;
                let result = (|| {
                    if let Some(initializer) = initializer { self.statement(initializer)?; }
                    self.scoped(body)
                })();
                self.loops -= 1;
                self.scopes.pop();
                self.types.pop();
                self.origins.pop();
                result
            }
            Stmt::While(_, body) | Stmt::DoWhile(body, _) => {
                self.loops += 1;
                let result = self.scoped(body);
                self.loops -= 1;
                result
            }
            Stmt::Switch(_, cases) => {
                if cases.iter().filter(|case| case.values.is_empty()).count() > 1 {
                    return Err("multiple default labels in switch".into());
                }
                self.switches += 1;
                self.scopes.push(HashSet::new());
                self.types.push(HashMap::new());
                self.origins.push(HashMap::new());
                let result = cases.iter().try_for_each(|case| self.statements(&case.body));
                self.scopes.pop();
                self.types.pop();
                self.origins.pop();
                self.switches -= 1;
                result
            }
            Stmt::Break if self.loops == 0 && self.switches == 0 => {
                Err("break outside loop or switch".into())
            }
            Stmt::Continue if self.loops == 0 => Err("continue outside loop".into()),
            Stmt::Return(None) if !self.returns_void => {
                Err("non-void function must return a value".into())
            }
            Stmt::Return(Some(value)) => self.check_conversion(value, &self.return_type),
            Stmt::Discard if self.stage.is_some_and(|stage| stage != Stage::Fragment) => {
                Err("discard is only valid in fragment execution".into())
            }
            _ => Ok(()),
        }
    }
}
